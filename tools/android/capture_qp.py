"""Record timestamped high-frequency GPU readings alongside an instrumented Turnip trace."""
import argparse
import shlex
import subprocess
import uuid
from pathlib import Path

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
    def __init__(self, serial, sweep, *, route_start=None):
        super().__init__(serial, route_start=route_start)
        self.sweep = sweep

    def settings(self, properties):
        return super().settings({**properties, "mgip.p0": str(self.sweep)})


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


def capture(device, folder, sampler, sdk, pose, period, count, metrics=METRICS):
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
        device.run(folder, "detail", pose, 300, 10,
                   on_warmup=lambda: record(device, folder, remote, period, count, metrics))
    finally:
        device.shell(f"rm -f {remote}/sample_qprofiler {remote}/{library.name} && rmdir {remote}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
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
    parser.add_argument("--metric", action="append", help="Select additional GPU metrics instead of the default group")
    args = parser.parse_args()
    metrics = (METRICS[0], *args.metric) if args.metric else METRICS
    pose = args.pose if args.route_start is None else -1
    capture(CounterCapture(args.serial, args.sweep, route_start=args.route_start),
            args.out, args.sampler, args.sdk, pose, args.us, args.count, metrics)


if __name__ == "__main__":
    main()
