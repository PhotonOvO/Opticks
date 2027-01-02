"""Separate ISA, workload, timing and optional hardware counter runs of Opticks GPU Test."""
import argparse
import contextlib
import json
import re
import shlex
import subprocess
import tarfile
import time
import uuid
from pathlib import Path

import cpu_wsi
import gpu_layers
import report_gpu_layers
import sdpcli

PACKAGE = "com.opticks.turnip"
LAUNCHER = "dev.opticks.gpulauncher"
BAR_MODES = ("default", "hidden", "scene")


def capture_directory(log, pid):
    """Resolve only this process's active ISA dump, including a PID reuse suffix."""
    paths = set(re.findall(r"\bmode=capture dir=\S+/(files/isa-\d+(?:-[A-Za-z0-9]{6})?) active=1\b", log))
    if len(paths) != 1:
        raise RuntimeError("Missing or ambiguous ISA capture directory")
    path = paths.pop()
    if path.split("-")[1] != pid:
        raise RuntimeError("ISA capture directory belongs to another process")
    return path


def launch_command(bars):
    prefix = f"am start -W -n {PACKAGE}/"
    if bars is None:
        return prefix + "android.app.NativeActivity"
    if bars not in BAR_MODES:
        raise ValueError("Unknown playback window mode")
    value = "false" if bars == "default" else "true"
    scene = " --ez opticks.surface true" if bars == "scene" else ""
    return prefix + f"com.opticks.playback.PlaybackActivity --ez opticks.immersive {value}{scene}"


def check_scene_layer(layers, log):
    # Old playback APKs silently ignore the surface extra.
    prefix = f"SurfaceView[{PACKAGE}/com.opticks.playback.PlaybackActivity](BLAST)#"
    matches = [name for name in layers if name.startswith(prefix) and name[len(prefix):].isdigit()]
    buffers = set(re.findall(r"panel=\d+x\d+ buffer=(\d+x\d+)", log))
    if len(matches) != 1 or buffers != {"1280x720"}:
        raise RuntimeError(f"Expected one 720p playback surface, found {matches}, buffers={buffers}")


def present_buffers(text, spare_image):
    """Validate the requested WSI count independently of the renderer frame slots."""
    # Android may recreate the same surface during initialization. Do not mix
    # different configurations or a swapchain replacement during playback.
    startup, _, playback = text.partition("submit_phase ")
    rows = {tuple(line.split()[1:]) for line in startup.splitlines() if line.startswith("present_buffers ")}
    if len(rows) != 1 or "present_buffers " in playback:
        raise ValueError("Expected stable playback swapchain buffer counts")
    row = rows.pop()
    minimum, maximum, slots, requested, actual = map(int, row)
    if not (0 < minimum <= slots <= requested <= actual and
            (maximum == 0 or actual <= maximum) and requested == slots + int(spare_image)):
        raise ValueError(f"Unexpected swapchain configuration {row}")
    return dict(minimum=minimum, maximum=maximum, slots=slots, requested=requested, actual=actual)


def submit_phase_stats(text, requested, end=None):
    """Verify the playback build actually used the requested phase after warmup."""
    waits, wakeup = [], []
    previous = 0
    for line in text.splitlines():
        if not line.startswith("submit_phase "):
            continue
        frame, present, phase, before, goal, after = map(int, line.split()[1:])
        if frame <= previous or phase != requested or not 0 < before <= after:
            raise ValueError("Invalid submit phase trace")
        previous = frame
        if frame <= 120 or (end is not None and frame > end):
            continue
        waits.append((after - before) / 1e6)
        if goal:
            if not present or not before < goal <= after:
                raise ValueError("Invalid submit deadline or interrupted sleep")
            wakeup.append((after - goal) / 1e6)
    if end is not None and len(waits) != end - 120:
        raise ValueError("Missing submit phase records in the timing window")
    if not wakeup:
        raise ValueError("No scheduled submits after warmup. Check the APK and 60 Hz feedback")
    return dict(phase_us=requested, frames=len(waits), slept=len(wakeup),
                delay_ms=gpu_layers.distribution(waits), overshoot_ms=gpu_layers.distribution(wakeup))


class Device:
    def __init__(self, serial, *, route_start=None, bars=None, submit_phase_us=0, spare_image=False,
                 cpu_timing=False):
        self.cpu_timing = cpu_timing
        if type(submit_phase_us) is not int or not 0 <= submit_phase_us <= 16666:
            raise ValueError("Submit phase must be 0..16666 microseconds")
        self.submit_phase_us = submit_phase_us
        if type(spare_image) is not bool or (spare_image and not submit_phase_us):
            raise ValueError("An extra present image requires a submit phase")
        self.spare_image = spare_image
        if route_start is not None and (type(route_start) is not int or not 0 <= route_start < 120):
            raise ValueError("Route start must be a whole second in [0, 120)")
        self.route_start = route_start
        self.launch = launch_command(bars)
        self.scene_surface = bars == "scene"
        self.adb = ["adb", "-s", serial]

    def shell(self, command):
        return subprocess.check_output(self.adb + ["shell", "-T", command],
                                       timeout=35).decode(errors="replace").strip()

    def focus(self):
        return self.shell("dumpsys window | grep 'mCurrentFocus='")

    def pull_private(self, name, path):
        with path.open("wb") as out:
            subprocess.run(self.adb + ["exec-out", "run-as", PACKAGE, *name],
                           check=True, timeout=90, stdout=out)

    @contextlib.contextmanager
    def settings(self, properties):
        old = self.shell("settings get system peak_refresh_rate")
        if old != "null" and not re.fullmatch(r"[0-9.]+", old):
            raise ValueError("Unexpected refresh rate")
        with contextlib.ExitStack() as stack:
            stack.callback(self.shell, "settings delete system peak_refresh_rate" if old == "null"
                           else "settings put system peak_refresh_rate " + old)
            self.shell("settings put system peak_refresh_rate 60")
            for key, value in properties.items():
                name = "debug." + key
                saved = self.shell("getprop " + name)
                if saved == value:
                    continue
                stack.callback(self.shell, f"setprop {name} {shlex.quote(saved)}")
                self.shell(f"setprop {name} {shlex.quote(value)}")
                if self.shell("getprop " + name) != value:
                    raise RuntimeError(f"Cannot set {name}")
            yield

    def run(self, dest, kind, pose, end, period, sdpcli_dir=None, *, on_warmup=None, sample_after=168):
        if self.route_start is not None and pose != -1:
            raise ValueError("A route offset requires a moving camera")
        focus = self.focus()
        if PACKAGE in focus or not re.search(r"(?:com\.miui\.home|launcher|gpulauncher)", focus, re.I):
            raise RuntimeError("Return to the home screen before capturing")
        if self.shell(f"run-as {PACKAGE} sh -c 'test ! -e files/isa-mode && echo ready'") != "ready":
            raise RuntimeError("Test package is not ready")
        if self.shell("getprop debug.mesa.tu.debug") or self.shell("getprop debug.mesa.tu.autotune.flags"):
            raise RuntimeError("Turnip debug overrides are active")
        dest.mkdir()
        trace_file = f"/data/user/0/{PACKAGE}/files/tu-{uuid.uuid4().hex[:12]}.txt"
        detail = kind == "detail"
        properties = {"mgip.stats": str(period if detail or kind == "workload" else 0), "mgip.pose": str(pose),
                      "mgip.pose_scale": "100", "mgip.scale": "100",
                      "mgip.route_start": "" if self.route_start is None else str(self.route_start),
                      "mgip.grass": "1", "mgip.adaptive": "0",
                      "mgip.submit_phase_us": str(self.submit_phase_us) if self.submit_phase_us else "",
                      "mgip.spare_image": "1" if self.spare_image else "",
                      "mgip.cpu_wsi": "1" if self.cpu_timing and kind == "timing" else "",
                      "mgip.jitter": "1", "mgip.animate": "0", "mgip.lighting_replay": "0",
                      "mesa.gpu.traces": "print" if detail else "",
                      "mesa.gpu.tracefile": trace_file if detail else "",
                      "mesa.tu.gpu.tracepoint": "+draw" if detail else ""}
        mode = "capture" if kind == "isa" else "timing"
        with self.settings(properties):
            self.shell(f"am start -W -n {LAUNCHER}/.Home")
            time.sleep(.7)
            if LAUNCHER not in self.focus():
                raise RuntimeError("Launcher unavailable")
            self.shell("am force-stop " + PACKAGE)
            try:
                self.shell(f"run-as {PACKAGE} sh -c 'mkdir -p files && echo {mode} > files/isa-mode'")
                self.shell(self.launch)
                pid = self.shell("pidof " + PACKAGE)
                if not pid.isdigit():
                    raise RuntimeError("Missing app process")
                print(kind, pose, pid, flush=True)
                remote = f"/sdcard/Android/data/{PACKAGE}/files/frame-{pid}.log"
                deadline = time.monotonic() + end/25 + 45
                log_command = f"logcat -d --pid={pid} -s MGIP:I GpuChoice:I OpticksISA:I"
                startup = ""
                while time.monotonic() < deadline:
                    time.sleep(1.2)
                    if PACKAGE not in self.focus():
                        raise RuntimeError("App left foreground")
                    tail = self.shell(f"tail -n 1500 {remote} 2>/dev/null || true")
                    ids = re.findall(r"frame_id=(\d+) gpu_span_ms=", tail)
                    if on_warmup and ids and int(ids[-1]) > sample_after:
                        started = time.monotonic()
                        on_warmup()
                        deadline += time.monotonic() - started
                        on_warmup = None
                        if PACKAGE not in self.focus() or self.shell("pidof " + PACKAGE) != pid:
                            raise RuntimeError("Target changed during sampling")
                        continue
                    if pose == -1 and ids and not startup:
                        # Retain startup configuration before logcat rolls over.
                        startup = self.shell(log_command)
                    if ids and int(ids[-1]) > end + 10:
                        break
                else:
                    raise TimeoutError("Missing frame data")
                log = self.shell(log_command)
                if startup and "Driver selection PASS Mesa Turnip" not in log:
                    log = startup + "\n" + log
                (dest / "log.txt").write_text(log, encoding="utf-8")
                if self.scene_surface:
                    layers = self.shell("dumpsys SurfaceFlinger --list").splitlines()
                    check_scene_layer(layers, log)
                    (dest / "scene-layers.txt").write_text(
                        "\n".join(layer for layer in layers if PACKAGE + "/" in layer), encoding="utf-8")
                required = ["Driver selection PASS Mesa Turnip", "adaptive=0", "resolve=sgsr2",
                            "grass_range=60.0", "raster=software", f"fixed_time={pose}.0",
                            f"driver=18 capture={int(kind == 'isa')}"]
                if self.route_start is not None and set(re.findall(r"route_start=(\d+)", log)) != {str(self.route_start)}:
                    raise RuntimeError("Motion capture requires an offset-aware trace build")
                dims = set(re.findall(r"render=(\d+x\d+) viewport=(\d+x\d+)", log))
                if dims != {("1280x720", "1280x720")} or not all(x in log for x in required):
                    raise RuntimeError(f"Unexpected configuration, inspect {dest / 'log.txt'}")
                if kind == "counters":
                    def check_frame():
                        if PACKAGE not in self.focus() or self.shell("pidof " + PACKAGE) != pid:
                            raise RuntimeError("Target changed during counter collection")
                        tail = self.shell(f"tail -n 1500 {remote}")
                        return int(re.findall(r"frame_id=(\d+) gpu_span_ms=", tail)[-1])

                    sdpcli.capture(self, sdpcli_dir, dest, pose, check_frame)
                subprocess.run(self.adb + ["pull", remote, str(dest / "frame.log")], check=True, timeout=60)
            finally:
                self.shell("am force-stop " + PACKAGE)
                self.shell(f"run-as {PACKAGE} rm -f files/isa-mode")
                if LAUNCHER in self.focus():
                    self.shell("input keyevent HOME")
        if detail:
            self.pull_private(["cat", trace_file], dest / "trace.txt")
            if b"start_cmd_buffer" not in (dest / "trace.txt").read_bytes()[:4096]:
                raise RuntimeError("No Turnip u_trace data")
            self.shell(f"run-as {PACKAGE} rm -f {trace_file}")
        if self.cpu_timing and kind == "timing":
            cpu_wsi.export(dest, end, self.submit_phase_us)
        if self.submit_phase_us:
            text = (dest / "frame.log").read_text(encoding="utf8")
            stats = submit_phase_stats(text, self.submit_phase_us, end if kind == "timing" else None)
            if self.spare_image or "present_buffers " in text:
                stats["buffers"] = present_buffers(text, self.spare_image)
            (dest / "submit_phase.json").write_text(json.dumps(stats, indent=2), encoding="utf8")
        if kind == "isa":
            archive = dest / "isa.tar"
            self.pull_private(["tar", "-C", capture_directory(log, pid), "-cf", "-", "."], archive)
            with tarfile.open(archive) as tar:
                tar.extractall(dest / "raw", filter="data")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--submit-phase-us", type=int, default=0, help="60 Hz submit phase in us, 0 disables pacing")
    parser.add_argument("--spare-image", action="store_true", help="Request one spare WSI image with --submit-phase-us")
    parser.add_argument("--cpu-wsi", action="store_true", help="Record CPU wall and thread time on a timing route")
    parser.add_argument("--playback-bars", choices=BAR_MODES, help="Use the optional PlaybackActivity APK")
    parser.add_argument("--out", type=Path, required=True)
    scene = parser.add_mutually_exclusive_group()
    scene.add_argument("--pose", type=int, default=0, choices=range(120), metavar="SECOND")
    scene.add_argument("--route", action="store_true", help="Time moving playback only, default 7200 frames.")
    scene.add_argument("--route-start", type=int, choices=range(120), metavar="SECOND",
                       help="Start moving playback here, including warmup. Requires route_clock support.")
    parser.add_argument("--workload", action="store_true",
                        help="Collect pipeline statistics instead of clean timing on a moving route")
    parser.add_argument("--trace-only", action="store_true",
                        help="Capture only Turnip draw traces without pipeline statistics (default 180 frames)")
    parser.add_argument("--frames", type=int)
    parser.add_argument("--period", type=int, default=10)
    parser.add_argument("--kgsl", type=Path)
    parser.add_argument("--sdpcli", type=Path, metavar="DIR",
                        help="Extracted Android CLI directory. Adds a dedicated realtime counter run.")
    args = parser.parse_args()
    args.route = args.route or args.route_start is not None
    if args.cpu_wsi and (not args.route or args.trace_only or args.workload):
        parser.error("--cpu-wsi requires a timing route without GPU tracing or statistics")
    if args.trace_only and (args.workload or args.sdpcli or args.kgsl):
        parser.error("--trace-only requires an independent run without queries or counters")
    if args.workload and not args.route:
        parser.error("--workload requires --route or --route-start")
    if args.route and (args.sdpcli or args.kgsl):
        parser.error("Collect hardware counters separately from route timing")
    if args.frames is None:
        args.frames = 180 if args.trace_only else (7200 if args.route else 480)
    maximum = 7200 if args.route else 3600
    if not 180 <= args.frames <= maximum or not 1 <= args.period <= min(args.frames, 600):
        parser.error(f"Choose 180–{maximum} measured frames and a sample period of 1–600 within the run")
    d = Device(args.serial, route_start=args.route_start, bars=args.playback_bars,
               submit_phase_us=args.submit_phase_us, spare_image=args.spare_image, cpu_timing=args.cpu_wsi)
    if args.sdpcli and not (args.sdpcli / "sdpcli").is_file():
        parser.error("Expected an Android sdpcli executable in --sdpcli DIR")
    if d.shell("am get-current-user") != "0":
        parser.error("This test harness targets Android user 0")
    args.out.mkdir(parents=True)
    if args.trace_only:
        dest = args.out / "traceOnly"
        pose = -1 if args.route else args.pose
        d.run(dest, "detail", pose, args.frames + 120, 0)
        l2, l4 = gpu_layers.frame_stats(dest / "frame.log", 120, args.frames)
        paths = gpu_layers.trace_stats(dest / "trace.txt", {}, 120, args.frames)
        report = dict(pose=pose, route_start=args.route_start, L2=l2, L4=l4, trace_only=True)
        (dest / "data.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        (dest / "paths.json").write_text(json.dumps(paths, indent=2), encoding="utf-8")
        if l2["enabled"] or l2["scopes"] or l2["read_errors"] or paths["missing"]:
            raise RuntimeError("Unexpected pipeline statistics or incomplete Turnip trace")
        print("Render paths", paths["modes"], "Exclude this run from timing.")
        return
    if args.route:
        dest = args.out / "route"
        d.run(dest, "workload" if args.workload else "timing", -1, args.frames + 120, args.period)
        l2, l4 = gpu_layers.frame_stats(dest / "frame.log", 120, args.frames)
        if args.workload and (not l2["enabled"] or l2["read_errors"] or
                              l2["scopes"].get("OpaqueMDI", {}).get("vs", {}).get("n") != l2["expected"]):
            raise RuntimeError("Incomplete Opaque MDI pipeline statistics")
        report = dict(pose=-1, route_start=args.route_start, L2=l2, L4=l4)
        (dest / "data.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        if args.workload:
            print("Workload samples", l2["expected"], "per scope. Exclude this run from timing.")
            return
        print("Route GPU", l4["gpu_ms"], "peak", l4["slowest_frames"][0]["gpu_ms"],
              "over budget", l4["gpu_over_budget"], "present >25 ms", l4["present_over_25ms"])
        if l4["missing_intervals"]:
            raise RuntimeError("Incomplete route presentation timing. Inspect route/data.json")
        return
    for kind in ("isa", "detail", "timing"):
        d.run(args.out / kind, kind, args.pose, 300 if kind == "isa" else args.frames+120, args.period)
    counters = None
    if args.sdpcli:
        counters = args.out / "counters"
        # Startup can lose the first viewport log during asset load. Wait for
        # the next resolution report before validating the counter run.
        d.run(counters, "counters", args.pose, 301, args.period, args.sdpcli)
    report = gpu_layers.analyze(args.out / "isa/raw/index.tsv", args.out / "detail/frame.log",
                                args.out / "detail/trace.txt", args.out / "timing/frame.log",
                                args.kgsl, 120, args.frames, counters)
    report["pose"] = args.pose
    (args.out / "layers.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    (args.out / "index.html").write_text(report_gpu_layers.render([report]), encoding="utf-8")
    print("GPU", report["L4"]["gpu_ms"])
    if counters:
        stats = report["L3"]["sdpcli"]
        print("Realtime metrics with nonzero samples", stats["nonzero"], "/", len(stats["metrics"]))
        if not stats["nonzero"]:
            raise RuntimeError("No nonzero realtime GPU counters")
    if (not report["L1"]["executables"] or report["L1"]["errors"] or
            not report["L2"]["scopes"] or report["L2"]["read_errors"] or
            report["L3"]["turnip"]["missing"] or report["L4"]["missing_intervals"]):
        raise RuntimeError("Incomplete capture. Inspect layers.json and the per-run logs.")


if __name__ == "__main__":
    main()
