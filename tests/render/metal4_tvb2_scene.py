"""Compare HMobile opaque visibility against hardware raster on glTF scene cameras.

Requires Pillow and NumPy. The viewer must be built with Metal 4.
"""
import argparse
import json
from pathlib import Path
import subprocess

import numpy as np
from PIL import Image


def render(viewer, scene, mode, enabled, output):
    result = subprocess.run(
        [viewer, scene, "--scene-camera", "pipeline=HMobile", "probe_gi=0",
         "taa=0", "bloom=0", "preview_sun=1", f"debug_view={mode}",
         f"tvb2={int(enabled)}", "--output", output],
        capture_output=True, text=True, timeout=90)
    if result.returncode:
        raise RuntimeError(result.stdout + result.stderr)
    stats = next(json.loads(line) for line in reversed(result.stdout.splitlines())
                 if line.startswith('{"'))
    if stats["tvb2_active"] != enabled or stats["probe_dispatch"]:
        raise RuntimeError(f"Unexpected render path: {stats}")
    with Image.open(output) as image:
        return np.asarray(image.convert("RGB"), dtype=np.int16), stats["tvb2_triangles"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("scenes", type=Path, nargs="+")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    failed = False
    for scene in args.scenes:
        for mode, name in enumerate(("shaded", "albedo", "normal", "depth", "roughness", "metallic")):
            prefix = f"{scene.stem}-{name}"
            reference, _ = render(args.viewer, scene, mode, False, args.output / f"{prefix}-hw.png")
            actual, triangles = render(args.viewer, scene, mode, True, args.output / f"{prefix}-tvb.png")
            delta = np.abs(actual - reference)
            fraction = (delta.max(axis=2) > 10).mean()
            print(f"{prefix} triangles={triangles} mean={delta.mean():.4f} over10={fraction:.3%}", flush=True)
            # Display-space smoke checks. These do not establish float depth parity.
            failed |= fraction > 0.02 or delta.mean() > 3
    if failed:
        raise SystemExit("Inspect image pairs for visibility or material differences")


if __name__ == "__main__":
    main()
