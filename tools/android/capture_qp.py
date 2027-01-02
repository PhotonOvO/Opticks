"""Record GPU readings with a Turnip trace or just frequency on a moving route."""
import argparse
import contextlib
import shlex
import subprocess
import uuid
from pathlib import Path

from capture_gpu_layers import BAR_MODES, Device
from tile_route import RouteCapture
from qp_timeline import read_samples

METRICS = (
    "GPU Average Frequency", "% Vertex Fetch Stall", "% Shaders Busy",
    "% Shader ALU Capacity Utilized", "% Texture Fetch Stall", "% Texture Pipes Busy",
    "% Stalled on System Memory", "% Shaders Stalled", "Vertices Shaded / Second",
    "Fragments Shaded / Second", "Pre-clipped Polygons/Second", "% Time Shading Vertices",
    "% Time Shading Fragments", "Vertex Memory Read (Bytes/Second)",
    "Read Total (Bytes/sec)", "Write Total (Bytes/sec)", "% Wave Context Occupancy",
)


class CounterCapture(RouteCapture):
    def __init__(self, serial, sweep, *, route_start=None, bars=None, submit_phase_us=0, spare_image=False):
        super().__init__(serial, route_start=route_start, bars=bars, submit_phase_us=submit_phase_us,
                         spare_image=spare_image)
        self.sweep = sweep

    def settings(self, properties):
        return super().settings({**properties, "mgip.p0": str(self.sweep)})


class ClockCapture(Device):
    """Use normal frame queries, without Turnip tracing or statistics queries."""

    def settings(self, properties):
        return super().settings({**properties, "mgip.clock_bounds": "1"})


def record(device, folder, remote, period, count, metrics):
    command = shlex.join(["./sample_qprofiler", str(period), str(count), *metrics])
    args = [*device.adb, "shell", "-T", f"cd {remote} && echo $$ >&2 && LD_LIBRARY_PATH=. exec {command}"]
    with (folder / "qp.csv").open("wb") as out, (folder / "qp.log").open("wb") as log:
        result = subprocess.run(args, stdout=out, stderr=log, timeout=30 + count * period / 500_000)
    pid = (folder / "qp.log").read_text(errors="replace").partition("\n")[0].strip()
    if pid.isdigit():
        messages = device.shell(f"logcat -d --pid={pid} -v brief -s QProfiler:V")
        (folder / "messages.txt").write_text(messages, encoding="utf8")
    if result.returncode:
        raise RuntimeError(f"QProfiler sampler failed, inspect {folder / 'qp.log'}")
    data = read_samples(folder / "qp.csv")
    if len(data) != count + 1 or tuple(data[0][2]) != tuple(metrics):
        raise ValueError("Incomplete QProfiler capture")


@contextlib.contextmanager
def surface_trace(device, folder, duration_ms):
    """Record system graphics events over the same time span as the counter reads."""
    if type(duration_ms) is not int or not 1 <= duration_ms <= 120_000:
        raise ValueError("Perfetto duration must be 1..120000 ms")
    remote = "/data/misc/perfetto-traces/opticks-" + uuid.uuid4().hex + ".pftrace"
    config = folder / "perfetto.pbtxt"
    config.write_text("""buffers { size_kb: 49152 fill_policy: RING_BUFFER }
buffers { size_kb: 8192 fill_policy: RING_BUFFER }
data_sources { config { name: "linux.ftrace" target_buffer: 0 ftrace_config {
 ftrace_events: "ftrace/print"
 atrace_categories: "gfx"
 atrace_apps: "com.opticks.turnip"
} } }
data_sources { config { name: "android.surfaceflinger.frametimeline" target_buffer: 1 } }
duration_ms: %d
""" % duration_ms, encoding="ascii")
    command = [*device.adb, "shell", "-T", "perfetto --txt -c - -o " + remote]
    with config.open("rb") as source, (folder / "perfetto.log").open("wb") as log:
        job = subprocess.Popen(command, stdin=source, stdout=log, stderr=log)
        try:
            yield
            if job.wait(timeout=duration_ms / 1000 + 10):
                raise RuntimeError(f"Perfetto failed, inspect {folder / 'perfetto.log'}")
            trace = folder / "trace.pftrace"
            subprocess.run([*device.adb, "pull", remote, str(trace)], check=True, timeout=90)
            if not trace.stat().st_size:
                raise RuntimeError("Empty Perfetto trace")
        finally:
            if job.poll() is None:
                try:
                    job.wait(timeout=duration_ms / 1000 + 10)
                except subprocess.TimeoutExpired:
                    job.kill()
                    job.wait()
            device.shell("rm -f " + remote)


def capture(device, folder, sampler, sdk, pose, period, count, metrics=METRICS, *,
            perfetto_ms=None, clock_frames=None):
    if isinstance(device, ClockCapture) or clock_frames is not None:
        if (not isinstance(device, ClockCapture) or type(clock_frames) is not int or
                not 1 <= clock_frames <= 7200 or device.route_start is None or pose != -1 or
                metrics != METRICS[:1] or perfetto_ms is not None):
            raise ValueError("Clock mode requires a moving route, 1..7200 frames and only GPU frequency")
    library = sdk / "bin/arm64-v8a/libQProfilerInterface.so"
    if not sampler.is_file() or not library.is_file():
        raise FileNotFoundError("Supply the built sampler and local ARM64 QProfiler SDK")
    if not 1000 <= period <= 50000 or not 100 <= count <= 120000 or period * count > 120_000_000:
        raise ValueError("Use a 1–50 ms poll interval and at most two minutes of samples")
    if folder.exists():
        raise FileExistsError(folder)
    if device.shell("am get-current-user") != "0":
        raise RuntimeError("This capture harness targets Android user 0")
    home = device.shell("cmd package resolve-activity --brief -a android.intent.action.MAIN -c android.intent.category.HOME")
    package = home.splitlines()[-1].partition("/")[0] if home else ""
    if not package or f" {package}/" not in device.focus():
        raise RuntimeError("Return to the Android home screen before starting this test")
    folder.parent.mkdir(exist_ok=True, parents=True)
    remote = "/data/local/tmp/opticks-qp-" + uuid.uuid4().hex
    device.shell("mkdir " + remote)
    try:
        for local, name in [(sampler, "sample_qprofiler"), (library, library.name)]:
            subprocess.run([*device.adb, "push", str(local), remote + "/" + name], check=True, timeout=30)
        device.shell("chmod 755 " + remote + "/sample_qprofiler")
        def sample():
            trace = (contextlib.nullcontext() if perfetto_ms is None
                     else surface_trace(device, folder, perfetto_ms))
            with trace:
                record(device, folder, remote, period, count, metrics)

        if clock_frames is None:
            device.run(folder, "detail", pose, 300, 10, on_warmup=sample)
        else:
            device.run(folder, "timing", pose, 120 + clock_frames, 0, on_warmup=sample, sample_after=1)
            if "clock_submit " not in (folder / "frame.log").read_text(encoding="utf8"):
                raise RuntimeError("Clock mode requires a build with clock bounds")
    finally:
        device.shell(f"rm -f {remote}/sample_qprofiler {remote}/{library.name} && rmdir {remote}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--submit-phase-us", type=int, default=0, help="60 Hz submit phase in us, 0 disables pacing")
    parser.add_argument("--spare-image", action="store_true", help="Request one spare WSI image with --submit-phase-us")
    parser.add_argument("--playback-bars", choices=BAR_MODES, help="Use the optional PlaybackActivity APK")
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--sampler", required=True, type=Path)
    parser.add_argument("--sdk", required=True, type=Path)
    camera = parser.add_mutually_exclusive_group()
    camera.add_argument("--pose", type=int, default=0, choices=range(120), metavar="SECOND")
    camera.add_argument("--route-start", type=int, choices=range(120), metavar="SECOND",
                        help="Play the moving route from this offset, including the warmup")
    parser.add_argument("--sweep", type=int, default=0, choices=(0, 34, 35))
    parser.add_argument("--us", type=int, default=1000)
    parser.add_argument("--count", type=int, default=9800)
    parser.add_argument("--perfetto-ms", type=int, help="Record concurrent Android graphics events for this duration")
    parser.add_argument("--clock-frames", type=int,
                        help="Collect only frequency and CPU bounds, without Turnip tracing. Requires --route-start")
    parser.add_argument("--metric", action="append", help="Select additional GPU metrics instead of the default group")
    args = parser.parse_args()
    metrics = (METRICS[0], *args.metric) if args.metric else METRICS
    pose = args.pose if args.route_start is None else -1
    if args.clock_frames is not None:
        if args.metric or args.sweep or args.perfetto_ms is not None or args.route_start is None:
            parser.error("--clock-frames requires --route-start and no other probes")
        device = ClockCapture(args.serial, route_start=args.route_start, bars=args.playback_bars,
                              submit_phase_us=args.submit_phase_us, spare_image=args.spare_image)
        metrics = METRICS[:1]
    else:
        device = CounterCapture(args.serial, args.sweep, route_start=args.route_start, bars=args.playback_bars,
                                submit_phase_us=args.submit_phase_us, spare_image=args.spare_image)
    capture(device, args.out, args.sampler, args.sdk, pose, args.us, args.count, metrics,
            perfetto_ms=args.perfetto_ms, clock_frames=args.clock_frames)


if __name__ == "__main__":
    main()
