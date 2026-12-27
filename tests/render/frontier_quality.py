"""Render and check Frontier linear outputs on a fixed Bistro West camera."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "blender"))
from frontier_compare import read


MODES = ("DiagnosticRaster", "HybridRT")
CHANNELS = ("Raw", "Direct", "Sun", "Local", "IndirectDiffuse", "IndirectSpecular",
            "Emission", "Normal", "Albedo", "Roughness", "Metallic", "ViewDepth", "Motion",
            "Transmission", "F0")


def capture(args, mode, vb, channel):
    path = args.output / f"{mode}-{vb}-{channel}.exr"
    if not args.check_only:
        cmd = [
            args.viewer, args.scene, "--scene-camera", "pipeline=Frontier",
            f"frontier_mode={mode}", f"tvb2={vb}", "frustum=1", "pt_sky=0.3",
            "point_power=1", "tonemap=AgX", f"frontier_aov={channel}",
            "rt_samples=2", "rt_bounces=3", f"rt_frames={args.frames}",
            "--hdr", path, "--output", path.with_suffix(".png"),
        ]
        print(path.stem, flush=True)
        with path.with_suffix(".log").open("w", encoding="utf-8") as log:
            subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, check=True,
                           env=dict(os.environ, MGIP_STRICT_HDR="1"))
    meta = json.loads(path.with_suffix(".exr.json").read_text(encoding="utf-8"))
    if (meta["mode"] != mode or meta["channel"] != channel or meta["denoised"]
            or meta["camera"] != "scene" or meta["tvb2_active"] != bool(vb)
            or meta["tvb2_requested"] != bool(vb) or meta["taa"] or meta["bloom"]
            or (mode == "HybridRT" and meta["rt_frames"] != args.frames)):
        raise ValueError(f"Incorrect render path or output for {path}")
    data = read(path)
    if data.shape != (540, 960, 3):
        raise ValueError(f"Unexpected resolution for {path}")
    return data, (meta["view_column_major"], meta["projection_column_major"])


def compare_sum(total, terms):
    # These are separate renders, not MRTs from the same invocation. Keep both
    # the strict binary16 closure result and the cross-render energy error.
    error = np.abs(total - sum(terms))
    bad = error > 0.002 * np.abs(total) + 3.0e-7
    return dict(mae=float(error.mean()), max_error=float(error.max()),
                relative_l1=float(error.sum() / max(np.abs(total).sum(), 1e-8)),
                outside_half_tolerance=int(bad.sum()), outlier_fraction=float(bad.mean()))


def measure(data):
    result = {}
    for term in ("Raw", "Direct", "Sun", "Local", "IndirectDiffuse", "IndirectSpecular", "Emission"):
        y = data[term] @ np.array([0.2126, 0.7152, 0.0722])
        result[term] = dict(road=float(y[383:518, 198:610].mean()),
                            facade=float(y[120:225, 74:300].mean()), frame=float(y.mean()))
    result["composition"] = compare_sum(data["Raw"], [
        data[k] for k in ("Direct", "IndirectDiffuse", "IndirectSpecular", "Emission")])
    result["direct"] = compare_sum(data["Direct"], [data["Sun"], data["Local"]])
    for key in CHANNELS:
        if key != "Motion" and data[key].std() < 1e-5:
            raise ValueError(f"Empty or constant {key} buffer")
    if np.abs(data["Motion"]).max() > 1e-4:
        raise ValueError("Unexpected motion at a locked camera")
    for key in ("Normal", "Albedo", "Metallic", "Roughness", "Transmission", "F0"):
        if data[key].min() < 0 or data[key].max() > 1:
            raise ValueError(f"Out of range {key}")
    sky = data["ViewDepth"][:, :, 0] == 0
    if any(np.any(data[k][sky]) for k in ("Emission", "Direct", "IndirectDiffuse", "IndirectSpecular")):
        raise ValueError("Sky contributed to a surface channel")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("scene", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--frames", type=int, default=8)
    parser.add_argument("--check-only", action="store_true")
    parser.add_argument("--strict", action="store_true", help="Require per-channel FP16 closure")
    args = parser.parse_args()
    args.output.mkdir(exist_ok=True, parents=True)
    camera = None
    result = {}
    failures = []
    for mode in MODES:
        for vb in (0, 1):
            data = {}
            for channel in CHANNELS:
                data[channel], matrices = capture(args, mode, vb, channel)
                if camera is None:
                    camera = matrices
                if camera != matrices:
                    raise ValueError("Camera changed between captures")
            name = f"{mode}-{vb}"
            result[name] = measure(data)
            for term in ("direct", "composition"):
                diff = result[name][term]
                if diff["relative_l1"] > 0.002 or diff["outlier_fraction"] > 0.003:
                    failures.append(f"{name} {term}: energy or sparse residual regression")
                if args.strict and diff["outside_half_tolerance"]:
                    failures.append(f"{name} {term}: per-channel FP16 closure failed")
            if not vb:
                normals = data["Normal"]
            else:
                error = float(np.abs(normals - data["Normal"]).mean())
                result[f"{mode}-normal-mae"] = error
                if error > 0.003:
                    raise ValueError(f"{mode} visibility normal mismatch: {error}")
    report = json.dumps(result, indent=2)
    (args.output / "lighting.json").write_text(report, encoding="utf-8")
    print(report)
    if failures:
        raise ValueError("\n".join(failures))


if __name__ == "__main__":
    main()
