"""Android-side M60 sampler. Retain raw device evidence if USB disconnects."""
import argparse
import csv
import hashlib
import json
import re
import shlex
import time
from pathlib import Path

import m60


def start(out, apk, package, warmup, seconds):
    if not re.fullmatch(r"[A-Za-z]\w*(?:\.[A-Za-z]\w*)+", package):
        raise ValueError("Invalid Android package")
    if warmup < 0 or not 60 <= seconds <= 86400:
        raise ValueError("Invalid capture duration")
    if m60.adb("shell", "getprop", "debug.mgip.pose"):
        raise ValueError("Clear debug.mgip.pose before benchmarking")
    pid = m60.adb("shell", "pidof", package)
    if not pid.isdecimal():
        raise ValueError("Expected one app process")
    layers = [s for s in m60.adb("shell", "dumpsys", "SurfaceFlinger", "--list").splitlines()
              if s.startswith(package + "/android.app.NativeActivity#")]
    if len(layers) != 1:
        raise ValueError(f"Expected one native layer, got {layers}")
    source = m60.adb("shell", "pm", "path", package).splitlines()[0].removeprefix("package:")
    digest = m60.adb("shell", "sha256sum", source).split()[0]
    if hashlib.sha256(apk.read_bytes()).hexdigest() != digest:
        raise ValueError("Installed APK mismatch")
    out.mkdir(parents=True)
    m60.collect(out)
    m60.save(out / "assets.json", m60.apk_assets(apk))
    remote = f"/data/local/tmp/m60-{pid}-{int(time.time())}"
    meta = dict(pid=pid, package=package, layer=layers[0], warmup=warmup, duration=seconds,
                sha256=digest, remote=remote)
    m60.save(out / "installed.json", meta)
    m60.adb("shell", "mkdir", remote)
    m60.adb("push", str(Path(__file__).with_suffix(".sh")), remote + "/run.sh")
    args = shlex.join([remote, pid, package, layers[0], str(warmup), str(seconds)])
    m60.adb("shell", f"cd {remote} && (nohup sh run.sh {args} </dev/null >surface.txt 2>errors.txt &)")
    print(meta, flush=True)


def parse(lines):
    period = None
    stamps = []
    batch = None
    for raw in lines:
        line = raw.strip()
        if line in ("BATCH", "DONE"):
            if batch is not None:
                if not batch or (stamps and stamps[-1] not in batch):
                    raise ValueError("Missing SurfaceFlinger overlap")
                stamps.extend(sorted(t for t in batch if t > stamps[-1]) if stamps else [max(batch)])
            if line == "DONE":
                return period, stamps
            batch = set()
            need_period = True
        elif line and batch is not None:
            if need_period:
                if period is not None and int(line) != period:
                    raise ValueError("Display period changed")
                period = int(line)
                need_period = False
            else:
                _, stamp, _ = map(int, line.split())
                if 0 < stamp < 2**63 - 1:
                    batch.add(stamp)
    raise ValueError("Capture has not finished")


def finish(out):
    meta = json.loads((out / "installed.json").read_text())
    remote = meta["remote"]
    if not re.fullmatch(r"/data/local/tmp/m60-\d+-\d+", remote) or not meta["pid"].isdecimal():
        raise ValueError("Invalid capture metadata")
    if not re.fullmatch(r"[A-Za-z]\w*(?:\.[A-Za-z]\w*)+", meta["package"]):
        raise ValueError("Invalid package")
    for name in ("surface.txt", "renderer.log", "thermal.txt", "errors.txt"):
        m60.adb("pull", f"{remote}/{name}", str(out / name))
    trace = f"/sdcard/Android/data/{meta['package']}/files/frame-{meta['pid']}.log"
    m60.adb("pull", trace, str(out / "timings.log"))
    with (out / "surface.txt").open() as f:
        period, stamps = parse(f)
    duration = meta["duration"]
    result = m60.score(stamps, period, duration)
    result.update(period_ns=period, layer=meta["layer"], duration=duration)
    with (out / "present.csv").open("x", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(["actual_present_ns"])
        writer.writerows([t] for t in stamps)
    m60.summarize(out, meta["warmup"], duration, result, stamps[:result["frames"]])


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=("start", "finish"))
    parser.add_argument("out", type=Path)
    parser.add_argument("--apk", type=Path)
    parser.add_argument("--package", default="com.opticks.sustained")
    parser.add_argument("--warmup", type=int, default=120)
    parser.add_argument("--seconds", type=int, default=3600)
    args = parser.parse_args()
    if args.action == "start":
        if not args.apk:
            parser.error("--apk is required")
        start(args.out, args.apk, args.package, args.warmup, args.seconds)
    else:
        finish(args.out)
