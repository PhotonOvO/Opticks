"""Run the Windows GPU acceptance suite against the prepared West fixture."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

import numpy as np
from PIL import Image

from frontier_compare import compare, read


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("fixture", type=Path)
    parser.add_argument("--seconds", type=int, default=3600)
    parser.add_argument("--scale", type=float, default=1.0)
    args = parser.parse_args()
    folder = args.fixture.resolve()
    viewer = args.viewer.resolve(strict=True)
    root = Path(__file__).resolve().parents[2]
    scene = folder / "west.gltf"
    if not scene.is_file() or not (folder/"cycles.exr").is_file():
        parser.error("Generate west.gltf and cycles.exr before acceptance")

    def capture(name, *options, mode="HybridRT", serial=False):
        env = os.environ.copy()
        env.pop("MGIP_VB2_SERIAL", None)
        if serial:
            env["MGIP_VB2_SERIAL"] = "1"
        log = folder / (name + ".log")
        cmd = [str(viewer), str(scene), "--scene-camera", "--output",
               str(folder / (name + ".png")), "pipeline=Frontier", "frontier_mode="+mode]
        if mode != "DiagnosticRaster":
            cmd.extend(["--hdr", str(folder / (name + ".exr"))])
        print("Running", name, flush=True)
        with log.open("w", encoding="utf8") as stream:
            subprocess.run(cmd+list(options), cwd=root, env=env, stdout=stream,
                           stderr=subprocess.STDOUT, check=True)
        meta = json.loads(log.read_text(encoding="utf8").strip().splitlines()[-1])
        enabled = "tvb2=1" in options
        if meta["tvb2_active"] != enabled or meta["async_visibility"] != (enabled and not serial):
            raise RuntimeError(f"{name} did not execute the expected visibility path")
        if meta["compute_atlas"] != (enabled and "atlas=1" in options):
            raise RuntimeError(f"{name} unexpected shadow atlas path")
        return meta

    for name, options in [("atlas-hw", []), ("atlas-vb", ["tvb2=1"])]:
        capture(name, "atlas=1", *options, mode="DiagnosticRaster")
    def preview(name):
        with Image.open(folder / (name + ".png")) as image:
            return np.asarray(image.convert("RGB"), dtype=np.float32)/255

    hardware = preview("atlas-hw")
    shadow_error = float(abs(hardware - preview("atlas-vb")).mean())
    if hardware.std() < .02 or shadow_error > .03:
        raise RuntimeError(f"Shadow comparison failed, display MAE {shadow_error}")

    normals = ("rt_view=Normal", "rt_frames=3")
    capture("normals-hw", *normals)
    capture("normals-vb2", "tvb2=1", *normals)
    capture("normals-serial", "tvb2=1", *normals, serial=True)
    sync_error = float(abs(read(folder/"normals-vb2.exr")-read(folder/"normals-serial.exr")).mean())
    if sync_error > .0001:
        raise RuntimeError(f"Queue mismatch, normal MAE {sync_error}")

    common = ("tvb2=1", "cycles_lights=1", "rt_frames=32")
    capture("PathTracing", "pt_samples=256", "pt_bounces=4", "cycles_lights=1", mode="PathTracing")
    capture("Frontier32", *common, "rt_samples=4", "rt_bounces=3")
    capture("fast", *common, "rt_samples=1", "rt_bounces=1")
    subprocess.run([sys.executable, str(root/"tests/render/frontier_bistro.py"), str(folder)], check=True)
    compare([folder/(name+".exr") for name in ("cycles", "fast", "Frontier32", "PathTracing")])
    report = {"shadow_display_mae": shadow_error, "serial_async_normal_mae": sync_error,
              "scale": args.scale, "duration_target": args.seconds}
    stats = capture("sustained", *common, "rt_samples=1", "rt_bounces=1",
                    f"scale={args.scale}", "--benchmark-seconds", str(args.seconds))
    bench = stats["benchmark"]
    report.update(bench)
    report["blocks_below_60"] = sum(x < 60 for x in bench["fps_per_120_frames"])
    (folder/"acceptance.json").write_text(json.dumps(report, indent=2), encoding="utf8")
    print({k: v for k, v in report.items() if k != "fps_per_120_frames"})
    if bench["seconds"] < args.seconds or bench["min_block_fps"] < 60:
        raise SystemExit("Duration or sustained 60 FPS target missed")


if __name__ == "__main__":
    main()
