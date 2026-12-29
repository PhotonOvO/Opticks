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


def render_matrix(args):
    for channel in CHANNELS:
        print(channel, flush=True)
        cmd = [args.viewer, args.scene, "--scene-camera", "--bistro-quality",
               "--frontier-matrix", args.output, f"frontier_aov={channel}",
               f"rt_frames={args.frames}", "raster_frames=3"]
        with (args.output / f"{channel}.log").open("w", encoding="utf-8") as log:
            subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, check=True,
                           env=dict(os.environ, MGIP_STRICT_HDR="1"))


def capture(args, mode, vb, channel, returning=False):
    suffix = "-return" if returning else ""
    path = args.output / f"{mode}-{vb}-{channel}{suffix}.exr"
    if not args.check_only and not args.matrix:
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
    if args.matrix:
        step = 4 if returning else 2 * vb + MODES.index(mode)
        if (meta["scene_uploads"] != 1 or meta["mode_switches"] != step or meta["revision"] != step + 1
                or meta["rt_reconstruction_active"] or meta["raster_history_frames"]
                or (mode == "DiagnosticRaster" and (not meta["soft_sun"] or meta["raster_frames"] != 3))):
            raise ValueError(f"Unexpected scene, path or history at step {step} for {path}")
    data = read(path)
    if data.shape != (540, 960, 3):
        raise ValueError(f"Unexpected resolution for {path}")
    return data, (meta["view_column_major"], meta["projection_column_major"])


def compare_sum(total, terms):
    # These are separate renders, not MRTs from the same invocation. Keep both
    # the strict binary16 closure result and the cross-render energy error.
    combined = sum(terms)
    error = np.abs(total - combined)
    tolerance = 0.002 * np.abs(total) + 3.0e-7
    bad = error > tolerance
    worst = None
    if bad.any():
        # The largest absolute error can still be in tolerance on a bright pixel.
        index = np.unravel_index(np.argmax(error - tolerance), error.shape)
        y, x, channel = map(int, index)
        worst = dict(x=x, y=y, channel="RGB"[channel], total=float(total[index]),
                     terms=[float(t[index]) for t in terms], combined=float(combined[index]),
                     residual=float(total[index] - combined[index]), tolerance=float(tolerance[index]))
    return dict(mae=float(error.mean()), max_error=float(error.max()),
                relative_l1=float(error.sum() / max(np.abs(total).sum(), 1e-8)),
                outside_half_tolerance=int(bad.sum()), outlier_fraction=float(bad.mean()),
                worst_outlier=worst)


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
    parser.add_argument("--matrix", action="store_true",
                        help="Use the Bistro preset and switch all four paths in one process per channel")
    parser.add_argument("--strict", action="store_true", help="Require per-channel FP16 closure")
    args = parser.parse_args()
    args.output.mkdir(exist_ok=True, parents=True)
    if args.matrix and not args.check_only:
        render_matrix(args)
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
                if args.matrix and mode == MODES[0] and not vb:
                    returned, matrices = capture(args, mode, vb, channel, returning=True)
                    if camera != matrices:
                        raise ValueError(f"Camera changed on return for {channel}")
                    diff = compare_sum(data[channel], [returned])
                    result.setdefault("raster-return", {})[channel] = diff
                    if diff["relative_l1"] > 0.002 or diff["outlier_fraction"] > 0.003:
                        failures.append(f"Raster {channel}: unexpected change after round trip")
            name = f"{mode}-{vb}"
            result[name] = measure(data)
            for term in ("direct", "composition"):
                diff = result[name][term]
                if diff["relative_l1"] > 0.002 or diff["outlier_fraction"] > 0.003:
                    failures.append(f"{name} {term}: energy or sparse residual regression")
                if args.strict and diff["outside_half_tolerance"]:
                    failures.append(f"{name} {term}: per-channel FP16 closure failed")
            if not vb:
                hardware = {k: data[k] for k in ("Normal", "Roughness", "Transmission", "F0")}
            else:
                for key, reference in hardware.items():
                    error = float(np.abs(reference - data[key]).mean())
                    result[f"{mode}-{key.lower()}-mae"] = error
                    if error > 0.003:
                        failures.append(f"{mode} visibility {key} mismatch: {error}")
    report = json.dumps(result, indent=2)
    (args.output / "lighting.json").write_text(report, encoding="utf-8")
    print(report)
    if failures:
        raise ValueError("\n".join(failures))


if __name__ == "__main__":
    main()
