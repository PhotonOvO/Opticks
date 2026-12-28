"""Measure resident Bistro throughput and GPU pass timestamps for four Frontier paths."""
import argparse
import json
import math
import os
from pathlib import Path
import subprocess


def inspect(meta, mode, vb, seconds):
    expected = dict(mode=mode, camera="scene", pipeline="Frontier", tvb2_requested=vb, tvb2_active=vb,
                    scene_uploads=1, channel="Beauty", render_width=960, render_height=540,
                    rt_reconstruction_active=mode == "HybridRT", vb_materials=False,
                    raster_history_frames=32 if mode == "DiagnosticRaster" else 0,
                    rt_frames=32 if mode == "HybridRT" else 0, bloom=True, exposure=1,
                    soft_sun=mode == "DiagnosticRaster", ssr=mode == "DiagnosticRaster",
                    gtao=mode == "DiagnosticRaster")
    for key, value in expected.items():
        if meta[key] != value:
            raise ValueError(f"{mode}/{vb} expected {key}={value}, got {meta[key]}")
    measured = meta["benchmark"]
    frames = measured["frames"]
    rates = measured["fps_per_120_frames"]
    if (not rates or frames != 120 * len(rates) or measured["seconds"] < seconds
            or not math.isclose(measured["fps"], frames / measured["seconds"])
            or not math.isclose(min(rates), measured["min_block_fps"])
            or not all(math.isfinite(fps) and fps > 0 for fps in rates)):
        raise ValueError("Incomplete benchmark blocks or invalid throughput")
    span = measured["gpu_span_ms"]
    passes = measured["gpu_pass_ms"]
    if not span or not passes or not frames * 0.9 <= span["samples"] <= frames or span["p50"] <= 0:
        raise ValueError("Missing GPU timestamp coverage")
    for stats in [span, *passes.values()]:
        if not (0 < stats["samples"] <= span["samples"]
                and 0 <= stats["p50"] <= stats["p95"] <= stats["p99"] < math.inf):
            raise ValueError(f"Invalid timestamp distribution {stats}")
    return measured


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("scene", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--seconds", type=int, default=10, help="Minimum timed seconds per combination")
    parser.add_argument("--check-only", action="store_true")
    args = parser.parse_args()
    if not 1 <= args.seconds <= 86400:
        parser.error("Expected 1–86400 seconds per path")
    args.output.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, MGIP_STRICT_HDR="1")
    env.pop("MGIP_FRONTIER_STATS", None)
    report = {}
    camera = None
    for mode in ("DiagnosticRaster", "HybridRT"):
        for vb in (False, True):
            name = f"{mode}-{int(vb)}"
            path = args.output / name
            if not args.check_only:
                cmd = [args.viewer, args.scene, "--scene-camera", "--bistro-quality",
                       f"frontier_mode={mode}", f"tvb2={int(vb)}", "--benchmark-seconds", str(args.seconds),
                       "--output", path.with_suffix(".png"), "--hdr", path.with_suffix(".exr")]
                with path.with_suffix(".log").open("w", encoding="utf-8") as log:
                    subprocess.run(cmd, check=True, stdout=log, stderr=subprocess.STDOUT, env=env)
            meta = json.loads(path.with_suffix(".exr.json").read_text(encoding="utf-8"))
            state = (meta["scene"], meta["backend"], meta["view_column_major"], meta["projection_column_major"],
                     meta["exposure"], meta["environment_intensity"], meta["environment_yaw_degrees"])
            if camera is None:
                camera = state
            if state != camera or Path(meta["scene"]).resolve() != args.scene.resolve():
                raise ValueError("Scene, camera, backend or lighting changed across measurements")
            report[name] = run = inspect(meta, mode, vb, args.seconds)
            gpu = run["gpu_span_ms"]
            print(f"{name} {run['fps']:.2f} fps, slowest block {run['min_block_fps']:.2f} fps, "
                  f"GPU P50/P95/P99 {gpu['p50']}/{gpu['p95']}/{gpu['p99']} ms", flush=True)
    (args.output / "budget.json").write_text(json.dumps(report, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
