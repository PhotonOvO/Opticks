"""Exercise a resident West scene across Frontier lighting and visibility changes."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "blender"))
from frontier_compare import read


def capture(args, channel):
    if not args.check_only:
        cmd = [args.viewer, args.scene, "--scene-camera", "--bistro-quality",
               "--frontier-matrix", args.output, f"frontier_aov={channel}"]
        if args.material_bins:
            cmd.append("vb_materials=1")
        if channel != "Beauty":
            cmd.extend(("rt_frames=2", "raster_frames=2"))
        with (args.output / f"{channel}.log").open("w", encoding="utf-8") as log:
            subprocess.run(cmd, check=True, stdout=log, stderr=subprocess.STDOUT,
                           env=dict(os.environ, MGIP_STRICT_HDR="1"))
    frames = []
    for step, vb in enumerate((False, False, True, True, False)):
        mode = "HybridRT" if step % 2 else "DiagnosticRaster"
        name = f"{mode}-{int(vb)}-{channel}" + ("-return" if step == 4 else "")
        path = args.output / name
        meta = json.loads(path.with_suffix(".exr.json").read_text(encoding="utf-8"))
        if (meta["scene_uploads"] != 1 or meta["mode_switches"] != step or meta["revision"] != step + 1
                or meta["mode"] != mode or meta["tvb2_active"] != vb or meta["tvb2_requested"] != vb
                or meta["vb_materials"] != (vb and args.material_bins)
                or meta["channel"] != channel or meta["camera"] != "scene"):
            raise ValueError(f"Wrong active path or rebuilt scene for {name}")
        matrices = meta["view_column_major"], meta["projection_column_major"]
        if step == 0:
            camera = matrices
        if matrices != camera:
            raise ValueError(f"Camera changed at {name}")
        hdr = read(path.with_suffix(".exr"))
        if hdr.shape != (540, 960, 3) or hdr.std() < 1e-5:
            raise ValueError(f"Empty or invalid frame at {name}")
        if channel == "Beauty":
            if (meta["raster_history_frames"] != (0 if step % 2 else 32)
                    or meta["rt_reconstruction_active"] != bool(step % 2)):
                raise ValueError(f"Wrong reconstruction at {name}")
            with Image.open(path.with_suffix(".png")) as image:
                frames.append(np.asarray(image.convert("RGB"), dtype=np.float32) / 255)
        else:
            if (meta["raster_history_frames"] or meta["rt_reconstruction_active"]
                    or hdr.min() < 0 or hdr.max() > 1):
                raise ValueError(f"Invalid material output at {name}")
            frames.append(hdr)
    return frames


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("scene", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--check-only", action="store_true")
    parser.add_argument("--material-bins", action="store_true",
                        help="Check VB2 compute materials and the compact HybridRT surface")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    for channel in ("Roughness", "Normal", "Transmission", "F0", "Beauty"):
        print(channel, flush=True)
        frames = capture(args, channel)
        pairs = [(0, 2), (1, 3), (0, 4)]
        if channel != "Beauty":
            pairs.extend(((0, 1), (2, 3)))
        for i, j in pairs:
            error = float(np.abs(frames[i] - frames[j]).mean())
            print(f"  steps {i} and {j}: {error:.7f}", flush=True)
            if error > (0.005 if channel == "Beauty" else 0.003):
                raise ValueError(f"Unexpected {channel} change between steps {i} and {j}")


if __name__ == "__main__":
    main()
