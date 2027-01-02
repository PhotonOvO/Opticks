"""Collect device facts and score Android SurfaceFlinger presentation timestamps."""
import argparse
import csv
import hashlib
import json
import math
import re
from contextlib import contextmanager
import subprocess
import time
from bisect import bisect_left
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PACKAGE = "com.vkdemo"


def adb(*args):
    # Read-only polls can encounter a brief USB re-enumeration. Never invent
    # frames: sample() still requires overlapping, same-period SF batches.
    for attempt in range(5):
        try:
            return subprocess.check_output(["adb", *args], timeout=30, encoding="utf-8",
                                           errors="replace", stderr=subprocess.PIPE).strip()
        except subprocess.CalledProcessError as exc:
            if attempt == 4 or not any(s in exc.stderr for s in
                                       ("no devices/emulators found", "device offline", "device not found", "closed")):
                raise
            print("Retrying adb after:", exc.stderr.strip(), flush=True)
            time.sleep(.2)


def save(path, value):
    path.write_text(json.dumps(value, indent=2, allow_nan=False) + "\n", encoding="utf-8")


def apk_assets(path):
    import zipfile
    with zipfile.ZipFile(path) as archive:
        names = [name for name in archive.namelist() if name.startswith("assets/") and name.endswith(".gltf")]
        if len(names) != 1 and sorted(names) != ["assets/Bistro/bistro-grass.gltf", "assets/Bistro/bistro.gltf"]:
            raise ValueError("Expected exactly one M60 scene")
        models = [json.loads(archive.read(name)) for name in names]
        prefix = names[0].rsplit("/", 1)[0]
        files = set(names) | {p for p in archive.namelist() if p.startswith('assets/Lighting/') and not p.endswith('/')}
        if prefix == "assets/Bistro":
            files.add(f"{prefix}/camera.bin")
            if f"{prefix}/grass-patches.bin" in archive.namelist():
                files.update(f"{prefix}/{name}" for name in ("grass-patches.bin", "grass-bed.ktx2", "grass-tuft.ktx2"))
            if f"{prefix}/actor.skin" in archive.namelist():
                files.update(f"{prefix}/{name}" for name in ("actor.skin", "skeleton.ozz", "dance.ozz"))
        for group in ("images", "buffers"):
            for item in (item for model in models for item in model[group]):
                name = item["uri"]
                if Path(name).name != name:
                    raise ValueError(f"Unsupported packaged asset: {name}")
                files.add(f"{prefix}/{name}")
        return {name: hashlib.sha256(archive.read(name)).hexdigest() for name in sorted(files)}


def collect(out):
    out.mkdir(parents=True, exist_ok=True)
    raw = json.loads(adb("shell", "cmd", "gpu", "vkjson"))
    save(out / "vk.json", raw)
    gpu = next(d for d in raw["devices"] if "Adreno" in d["properties"]["deviceName"])
    p = gpu["properties"]
    v = int(p["apiVersion"])
    facts = {key: adb("shell", "getprop", key) for key in (
        "ro.product.model", "ro.build.fingerprint", "ro.build.version.sdk", "ro.soc.model")}
    facts.update(name=p["deviceName"], api=f"{v >> 22}.{v >> 12 & 1023}.{v & 4095}",
                 driver=int(p["driverVersion"]), display=adb("shell", "wm", "size"))
    save(out / "device.json", facts)
    save(out / "capabilities.json", {
        "advertised": {"extensions": sorted(x["extensionName"] for x in gpu["extensions"]),
                       "limits": p["limits"], "features": gpu["features"]},
        "enabled": None, "exercised": None})
    print(facts)


def score(stamps, period, duration=1200):
    if duration < 60:
        raise ValueError("Need at least one 60-second window")
    if len(stamps) < 2 or period <= 0 or any(b <= a for a, b in zip(stamps, stamps[1:])):
        raise ValueError("Invalid presentation series")
    hz = 1e9 / period
    multiple = round(hz / 60)
    if multiple < 1 or abs(hz / multiple - 60) > .6:
        raise ValueError(f"Not a 60 Hz cadence: {hz}")
    target = period * multiple
    end = stamps[0] + duration * 10**9
    if stamps[-1] < end:
        raise ValueError("Incomplete presentation interval")
    stamps = stamps[:bisect_left(stamps, end) + 1]
    gaps = sorted(b - a for a, b in zip(stamps, stamps[1:]))

    def rate(a, b):
        return (b - a) * 1e9 / (stamps[b] - stamps[a])

    def window(second, length):
        start = stamps[0] + second * 10**9
        first = bisect_left(stamps, start)
        last = bisect_left(stamps, start + length * 10**9)
        return rate(first, last) if last > first else 0.0

    worst, at = min((window(i, 60), i) for i in range(duration - 59))
    tail = window(max(0, duration - 300), min(duration, 300))
    fps = rate(0, len(stamps) - 1)
    late = sum(g > 1.5 * target for g in gaps) / len(gaps)
    p99 = gaps[math.ceil(.99 * len(gaps)) - 1]
    within_limits = (59.5 <= fps <= 60.6 and tail >= 59.5 and worst >= 59
                     and p99 <= 1.1 * target and late <= .005 and gaps[-1] <= 3 * target)
    slow = gaps[-math.ceil(len(gaps) / 100):]
    low = 1e9 * len(slow) / sum(slow)
    head10 = window(0, min(duration, 600))
    tail10 = window(max(0, duration - 600), min(duration, 600))
    return dict(one_percent_low=low, first_10m=head10, last_10m=tail10, frames=len(stamps),
                fps=fps, last_5m=tail, worst_60s=worst, worst_start_s=at,
                p99_ms=p99 / 1e6, max_ms=gaps[-1] / 1e6, late_ratio=late,
                within_limits=within_limits, cadence_pass=duration in (1200, 3600) and within_limits)


@contextmanager
def renderer_log(out, pid):
    with (out / "renderer.log").open("xb") as log:
        process = subprocess.Popen(["adb", "logcat", "--pid=" + pid, "-s", "MGIP"], stdout=log)
        try:
            yield
        finally:
            process.terminate()
            process.wait(timeout=10)


def match_timestamp(times, stamp, period):
    """Prefer exact timestamps, even for two presents inside the tolerance."""
    right = bisect_left(times, stamp)
    index = right
    if right and (right == len(times) or stamp - times[right - 1] < times[right] - stamp):
        index -= 1
    if index == len(times) or abs(times[index] - stamp) > period // 8:
        return None
    distance = abs(times[index] - stamp)
    if ((index and abs(times[index - 1] - stamp) == distance) or
            (index + 1 < len(times) and abs(times[index + 1] - stamp) == distance)):
        return None  # Equidistant or duplicate timestamps are ambiguous.
    return index


def correlate(stamps, lines, period):
    pairs = [(int(i), int(t)) for i, t in re.findall(r"present_id=(\d+) actual_ns=(\d+)", lines) if int(t)]
    pairs.sort(key=lambda pair: pair[1])
    # Allow small rounding differences, never a neighbouring display refresh.
    times = [t for _, t in pairs]
    matched = []
    for stamp in stamps:
        i = match_timestamp(times, stamp, period)
        if i is not None:
            matched.append(pairs[i][0])
    consecutive = all(b == a + 1 for a, b in zip(matched, matched[1:]))
    return dict(matched=len(matched), consecutive=consecutive and bool(matched),
                complete=bool(stamps) and len(matched) == len(stamps) and consecutive)


def frame_metrics(out, stamps, lines, period):
    presents = sorted((int(t), int(i)) for i, t in re.findall(r"present_id=(\d+) actual_ns=(\d+)", lines)
                      if int(t) > 0)
    times = [t for t, _ in presents]
    recorded = {int(i): (int(f), float(ms)) for i, f, ms in
                re.findall(r"serial=(\d+) frame_id=(\d+) cpu_record_ms=([0-9.]+)", lines)}
    gpu = {int(f): float(ms) for f, ms in re.findall(r"frame_id=(\d+) gpu_span_ms=([0-9.]+)", lines)}
    cpu_times, gpu_times = [], []
    with (out / "frame_metrics.csv").open("x", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(["surface_ns", "present_id", "actual_ns", "frame_id", "cpu_record_ms", "gpu_span_ms"])
        for stamp in stamps:
            index = match_timestamp(times, stamp, period)
            if index is None:
                writer.writerow([stamp, None, None, None, None, None])
                continue
            actual, serial = presents[index]
            frame, cpu = recorded.get(serial, (None, None))
            duration = gpu.get(frame)
            writer.writerow([stamp, serial, actual, frame, cpu, duration])
            if cpu is not None:
                cpu_times.append(cpu)
            if duration is not None:
                gpu_times.append(duration)

    def distribution(values):
        values.sort()
        return {"count": len(values), **{
            f"p{q}": values[math.ceil(q * len(values) / 100) - 1] if values else None
            for q in (50, 95, 99)}}

    return {"cpu_record_ms": distribution(cpu_times), "gpu_span_ms": distribution(gpu_times)}


def capture(out, warmup, duration, package):
    if adb("shell", "getprop", "debug.mgip.pose"):
        raise ValueError("Clear debug.mgip.pose before a moving benchmark")
    collect(out)
    pid = adb("shell", "pidof", PACKAGE)
    if not pid.isdecimal():
        raise RuntimeError("Expected one running application process")
    apk = adb("shell", "pm", "path", PACKAGE).splitlines()[0].removeprefix("package:")
    digest = adb("shell", "sha256sum", apk).split()[0]
    if hashlib.sha256(package.read_bytes()).hexdigest() != digest:
        raise ValueError("Installed APK does not match --apk")
    save(out / "installed.json", {"pid": pid, "sha256": digest})
    save(out / "assets.json", apk_assets(package))
    with renderer_log(out, pid):
        time.sleep(warmup)
        result, stamps = sample(out, duration)
        time.sleep(1)
        if adb("shell", "pidof", PACKAGE) != pid:
            raise RuntimeError("Application restarted")
    adb("pull", f"/sdcard/Android/data/{PACKAGE}/files/frame-{pid}.log", str(out / "timings.log"))
    summarize(out, warmup, duration, result, stamps)


def summarize(out, warmup, duration, result, stamps):
    lines = (out / "renderer.log").read_text(encoding="utf-8", errors="replace")
    lines += "\n" + (out / "timings.log").read_text(encoding="utf-8")
    result["correlation"] = correlate(stamps, lines, result["period_ns"])
    result["metrics"] = frame_metrics(out, stamps, lines, result["period_ns"])
    result["warmup"] = warmup
    result["first_5m"] = score(stamps, result["period_ns"], min(300, duration))["fps"]
    result["validation_off"] = "validation=0" in lines and "validation=1" not in lines
    result["screen_pass"] = (duration >= 300 and result["validation_off"] and
                             result["correlation"]["complete"] and result["within_limits"])
    result["evidence_complete"] = (result["screen_pass"] and warmup >= 120 and duration in (1200, 3600)
                                   and all(m["count"] == len(stamps) for m in result["metrics"].values()))
    gpu = result["metrics"]["gpu_span_ms"]
    result["hour_performance_pass"] = (
        duration == 3600 and "fixed_time=-1.0" in lines and result["evidence_complete"] and result["fps"] >= 59.9
        and result["one_percent_low"] >= 58 and result["last_10m"] >= .95 * result["first_10m"]
        and gpu["p95"] <= 14 and gpu["p99"] <= 16.67)
    save(out / "summary.json", result)
    print(result)


def native_layer(name, package):
    return name.startswith((package + "/android.app.NativeActivity#",
                            package + "/com.opticks.playback.PlaybackActivity#"))


def presentation_layers(names, package):
    # A BLAST child presents the scene independently of its static window.
    # Keep all candidates so that sample() still rejects ambiguous instances.
    scenes = [s for s in names if s.startswith(f"SurfaceView[{package}/") and "](BLAST)#" in s]
    return scenes or [s for s in names if native_layer(s, package)]


def sample(out, duration):
    layers = presentation_layers(adb("shell", "dumpsys", "SurfaceFlinger", "--list").splitlines(), PACKAGE)
    if len(layers) != 1:
        raise RuntimeError(f"Need one application buffer layer: {layers}")
    import shlex
    stamps = []
    period = None
    start = time.monotonic()
    next_thermal = start
    lost_overlap = False
    with (out / "present.csv").open("x", newline="") as f, (out / "thermal.txt").open("x") as t:
        writer = csv.writer(f)
        writer.writerow(["actual_present_ns"])
        while not stamps or stamps[-1] - stamps[0] < duration * 10**9:
            now = time.monotonic()
            if now - start > duration + 10:
                raise RuntimeError("SurfaceFlinger timestamps unavailable or stalled")
            lines = adb("shell", "dumpsys SurfaceFlinger --latency " + shlex.quote(layers[0])).splitlines()
            if not lines or (period is not None and period != int(lines[0])):
                raise RuntimeError(f"Missing layer or display period changed from {period} to {lines[:1]} at {now-start:.3f}s")
            period = int(lines[0])
            batch = sorted({int(row.split()[1]) for row in lines[1:] if len(row.split()) == 3
                            and 0 < int(row.split()[1]) < 2**63 - 1})
            if stamps and stamps[-1] not in batch:
                # A stalled host poll cannot establish continuous compositor coverage.
                # Keep the device log for diagnosis and reject this interval below.
                print("SurfaceFlinger lost overlap at", now - start, file=t, flush=True)
                lost_overlap = True
            fresh = batch[bisect_left(batch, stamps[-1]+1):] if stamps else batch[-1:]
            stamps.extend(fresh)
            writer.writerows([ts] for ts in fresh)
            f.flush()
            if now >= next_thermal:
                print(now - start, adb("shell", "dumpsys", "thermalservice"),
                      adb("shell", "dumpsys", "battery"), file=t, flush=True)
                memory = adb("shell", "dumpsys", "meminfo", PACKAGE)
                for row in memory.splitlines():
                    if "TOTAL PSS:" in row or "Graphics:" in row:
                        print(row, file=t)
                print("cpu_kHz", adb("shell", "cat /sys/devices/system/cpu/cpufreq/policy*/scaling_cur_freq"),
                      file=t, flush=True)
                next_thermal = now + 60
            time.sleep(.35)
    if lost_overlap:
        raise RuntimeError("Incomplete SurfaceFlinger interval, see renderer.log and thermal.txt")
    result = score(stamps, period, duration)
    result.update(period_ns=period, layer=layers[0], duration=duration,
                  status="Review thermal state, render quality and workload before acceptance")
    return result, stamps[:result["frames"]]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=("probe", "capture"))
    parser.add_argument("out", type=Path)
    parser.add_argument("--warmup", type=int, default=120)
    parser.add_argument("--seconds", type=int, default=3600)
    parser.add_argument("--apk", type=Path)
    parser.add_argument("--package", default=PACKAGE)
    args = parser.parse_args()
    if not re.fullmatch(r"[A-Za-z]\w*(?:\.[A-Za-z]\w*)+", args.package):
        parser.error("Invalid Android package")
    PACKAGE = args.package
    if args.out.exists():
        parser.error("Choose a new evidence directory")
    if args.action == "probe":
        collect(args.out)
    else:
        if args.seconds < 60 or args.warmup < 0:
            parser.error("Need >=60 seconds and nonnegative warmup")
        if not args.apk:
            parser.error("capture requires --apk for scene verification")
        capture(args.out, args.warmup, args.seconds, args.apk)
