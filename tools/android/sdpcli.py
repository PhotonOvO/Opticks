"""Optional Snapdragon Profiler Android realtime capture. No APK/layer is installed."""
import csv
import json
import math
import re
import subprocess
import uuid

# Names are from the realtime catalog. IDs vary between devices / OS versions.
# Collecting all 76 A7xx metrics at once silently zeroes five of them.
GROUPS = {
    "geometry": ("Clocks /", "GPU ", "% Vertex Fetch", "% Texture Fetch", "L1 Texture",
                 "% Texture L", "% Stalled on", "% Instruction Cache", "Pre-clipped",
                 "% Prims", "Average Vertices", "Reused Vertices", "Average Polygon",
                 "% LRZ", "LRZ "),
    "shader": ("% Shaders", "Vertices Shaded", "Fragments Shaded", "Vertex Instructions",
               "Fragment ", "Textures /", "ALU /", "EFU /", "% Time ", "% Shader ALU", "% Wave"),
    "texture": ("% Nearest", "% Linear", "% Anisotropic", "% Non-Base", "% Texture Pipes",
                "Read Total", "Write Total", "Texture Memory", "Vertex Memory", "SP Memory",
                "Avg Bytes", "Preemptions", "Avg Preemption"),
    "memory": ("% Kernel", "% Global", "% Image", "Local Memory", "Global Memory",
               "Avg Load-Store", "Load-Store", "% L1 Hit", "Bytes Data", "Global Buffer", "Global Image"),
    "other": ("",),
}


def catalog(text):
    """Return unique metric names and IDs from just the GPU section of r l -v."""
    result = {}
    active = False
    for line in text.splitlines():
        line = line.strip()
        if line == "GPU:":
            active = True
        elif active and re.fullmatch(r"[\w /-]+:", line):
            break
        elif active and (match := re.fullmatch(r"(\d+)\.\s+(.+)", line)):
            number, name = int(match[1]), match[2]
            if number in result.values() or name in result:
                raise ValueError("Ambiguous sdpcli metric " + line)
            result[name] = number
    if not result:
        raise ValueError("No realtime GPU metrics enumerated")
    return result


def groups(metrics):
    remaining = dict(metrics)
    result = {}
    for key, prefixes in GROUPS.items():
        names = [name for name in remaining if name.startswith(prefixes)]
        if names:
            result[key] = {name: remaining.pop(name) for name in names}
    return result


def capture(device, source, dest, pose, check_frame):
    """Run sequential groups in an already warmed, dedicated Opticks process."""
    remote = "/data/local/tmp/opticks-sdp-" + uuid.uuid4().hex
    device.shell("mkdir " + remote)
    try:
        for name in ("sdpcli", "libsysmon.so", "libsysmondomain.so",
                     "libsysmondomainV2.so", "libsysmonslpi.so"):
            path = source / name
            if path.is_file():
                subprocess.run(device.adb + ["push", str(path), remote + "/"], check=True, timeout=30)
        cli = f"cd {remote} && "
        version = device.shell(cli + "chmod 755 sdpcli && ./sdpcli --version").splitlines()[0]
        text = device.shell(cli + "./sdpcli r l -v 2>&1")
        (dest / "metrics.txt").write_text(text, encoding="utf-8")
        batches = groups(catalog(text))
        config = dict(version=version, pose=pose, period_ms=100, count=36, groups=list(batches),
                      frames={})
        for key, selection in batches.items():
            ids = ",".join(map(str, selection.values()))
            print("sdpcli", key, ids, flush=True)
            first = check_frame()
            # exec preserves the shell PID, so logcat can be restricted to this invocation.
            result = device.shell(cli + f"mkdir {key} && echo $$ && exec ./sdpcli r c "
                                  f"-c {config['count']} -p {config['period_ms']} -o {key} {ids} 2>&1")
            pid, _, output = result.replace("\r", "").partition("\n")
            if not pid.isdigit():
                raise RuntimeError(f"Unexpected sdpcli response: {result[:200]}")
            last = check_frame()
            if last <= first:
                raise RuntimeError("No new frames during " + key)
            config["frames"][key] = [first, last]
            log = device.shell(f"logcat -d --pid={pid} -v brief -s QProfiler:V")
            folder = dest / key
            subprocess.run(device.adb + ["pull", remote + "/" + key, str(folder)],
                           check=True, timeout=30)
            (folder / "profiler.log").write_text(output + "\n" + log, encoding="utf-8")
        (dest / "capture.json").write_text(json.dumps(config, indent=2), encoding="utf-8")
    finally:
        device.shell("rm -rf " + remote)


def read_columns(folder, names, count):
    files = list(folder.glob("*.csv"))
    if len(files) != 1:
        raise ValueError(f"Expected one realtime CSV in {folder}")
    with files[0].open(encoding="utf-8-sig", newline="") as f:
        rows = list(csv.reader(f))
    # The Android CLI terminates each row, including the header, with a comma.
    if rows and rows[0] and rows[0][-1] == "" and all(row and row[-1] == "" for row in rows):
        rows = [row[:-1] for row in rows]
    if (count < 2 or len(rows) != count + 1 or any(len(row) != len(names) for row in rows)
            or set(rows[0]) != set(names)):
        raise ValueError(f"Unexpected sdpcli CSV columns or sample count in {folder}")
    return dict(zip(rows[0], zip(*rows[2:])))  # Drop the first polling interval.


def metric_stats(name, samples, log, distribution):
    if any(f"GPU metric '{name}'" in line and "cannot be monitored" in line for line in log.splitlines()):
        return dict(status="unavailable", n=0)
    values = []
    for sample in samples:
        try:
            value = float(sample)
        except ValueError:
            continue
        if math.isfinite(value) and value >= 0 and ("%" not in name or value <= 100):
            values.append(value)
    rejected = len(samples) - len(values)
    if not values:
        return dict(status="invalid", n=0, rejected=rejected)
    status = "measured"
    if not any(values):
        status = "zero_only"
    elif f"'{name}' not defined correctly" in log:
        status = "definition_warning"
    elif name == "GPU % Utilization" and "Failed to query the max GPU frequency" in log:
        status = "fallback_clock"
    return dict(status=status, rejected=rejected, nonzero=sum(v > 0 for v in values),
                **distribution(values))


def summarize(folder, distribution):
    meta = json.loads((folder / "capture.json").read_text(encoding="utf-8"))
    batches = groups(catalog((folder / "metrics.txt").read_text(encoding="utf-8-sig")))
    if list(batches) != meta["groups"] or meta["period_ms"] <= 0:
        raise ValueError("Inconsistent sdpcli capture metadata")
    metrics, warnings = {}, set()
    for key, selection in batches.items():
        path = folder / key
        log = (path / "profiler.log").read_text(encoding="utf-8")
        if "Internal failure" in log:
            warnings.add("CLI 报告初始化异常，以下为独立校验的实时采样结果。")
        if "mismatch in the number of trace metrics" in log:
            warnings.add("不同 API 的 Trace 指标数量不一致。")
        if "GGPMCollector:" not in log:
            warnings.add("缺少硬件采集器日志，无法完整核对可用性。")
        columns = read_columns(path, selection, meta["count"])
        for name, number in selection.items():
            stats = metric_stats(name, columns[name], log, distribution)
            metrics[name] = dict(id=number, group=key, **stats)
    return dict(**meta, scope="device", metrics=metrics, warnings=sorted(warnings),
                nonzero=sum(bool(m.get("nonzero")) for m in metrics.values()))
