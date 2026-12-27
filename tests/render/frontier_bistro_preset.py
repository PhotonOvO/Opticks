"""Capture the Bistro quality matrix and check the active visibility and AA paths."""
import argparse
import json
import os
from pathlib import Path
import subprocess

import numpy as np
from PIL import Image


def capture(args, name, mode, vb, guide=False):
    target = args.output / name
    if not args.check_only:
        command = [args.viewer, args.scene, "--scene-camera", f"frontier_mode={mode}",
                   "--bistro-quality", f"tvb2={vb}", "--output", target.with_suffix(".png"),
                   "--hdr", target.with_suffix(".pfm")]
        if guide:
            command[2:2] = ["rt_frames=3", "frontier_aov=Normal"]
        print(name, flush=True)
        with target.with_suffix(".log").open("w", encoding="utf-8") as log:
            subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True,
                           env=dict(os.environ, MGIP_STRICT_HDR="1"))
    meta = json.loads(target.with_suffix(".pfm.json").read_text(encoding="utf-8"))
    hybrid = mode == "HybridRT"
    expected = dict(pipeline="Frontier", mode=mode, camera="scene", tvb2_requested=bool(vb),
                    tvb2_active=bool(vb), render_width=960, render_height=540,
                    taa=not hybrid, gtao=not hybrid, ssr=not hybrid, bloom=not guide,
                    channel="Normal" if guide else "Beauty", denoised=hybrid and not guide,
                    rt_reconstruction_active=hybrid and not guide,
                    raster_frames=0 if hybrid else 32, rt_frames=(3 if guide else 32) if hybrid else 0)
    if hybrid:
        expected.update(rays_per_lobe=2, max_bounces=3, rt_motion=True)
    else:
        expected.update(raster_history_frames=32, soft_sun=True)
    for key, value in expected.items():
        if meta[key] != value:
            raise ValueError(f"{name} {key} expected {value}, got {meta[key]}")
    with target.with_suffix(".pfm").open("rb") as source:
        if (source.readline().strip() != b"PF" or source.readline().split() != [b"960", b"540"]
                or float(source.readline()) != -1.0):
            raise ValueError(f"Unexpected PFM format for {name}")
        linear = np.fromfile(source, dtype="<f4").reshape(540, 960, 3)
    if not np.isfinite(linear).all() or linear.std() < 1e-5:
        raise ValueError(f"Invalid HDR image for {name}")
    with Image.open(target.with_suffix(".png")) as image:
        if image.size != (960, 540):
            raise ValueError(f"Unexpected output size for {name}")
        display = np.array(image.convert("RGB"), dtype=np.float32) / 255
    return display, (meta["view_column_major"], meta["projection_column_major"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("scene", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--check-only", action="store_true")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    _, camera = capture(args, "hq-normal", "HybridRT", 1, guide=True)
    images = {}
    result = {}
    for mode in ("DiagnosticRaster", "HybridRT"):
        for vb in (0, 1):
            images[mode, vb], matrices = capture(args, f"hq-{mode}-{vb}", mode, vb)
            if matrices != camera:
                raise ValueError("Camera changed across paths")
        error = float(np.abs(images[mode, 0] - images[mode, 1]).mean())
        result[f"{mode}-vb2"] = error
        if error > 0.005:
            raise ValueError(f"{mode} VB2 display RGB MAE {error} exceeds 0.005")
    for vb in (0, 1):
        result[f"lighting-vb{vb}"] = float(
            np.abs(images["HybridRT", vb] - images["DiagnosticRaster", vb]).mean())
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
