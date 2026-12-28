"""Compare linear Bistro West luminance on matched, mostly diffuse surfaces."""
import argparse
import json
from pathlib import Path

import numpy as np

from frontier_compare import read


REGIONS = {
    "road_shadow": np.s_[390:520, 180:610],
    "road_sun": np.s_[370:515, 820:930],
    "cafe": np.s_[116:226, 72:304],
    "arcade": np.s_[105:222, 572:661],
    "facade": np.s_[56:210, 801:908],
}
LIGHTS = ("Sun", "Local", "IndirectDiffuse", "IndirectSpecular", "Emission")
LUMA = np.array([0.2126, 0.7152, 0.0722], dtype="f")


def manifest(path):
    return json.loads(path.with_suffix(".exr.json").read_text(encoding="utf-8"))


def registered(path, reference, mode, vb, channel):
    data = manifest(path)
    for key in ("view_column_major", "projection_column_major", "environment_intensity",
                "environment_yaw_degrees", "point_power", "exposure", "backend", "materials", "textures"):
        if data[key] != reference[key]:
            raise ValueError(f"Reference mismatch for {key} in {path}")
    if (Path(data["scene"]).resolve() != Path(reference["scene"]).resolve() or data["camera"] != "scene"
            or data["mode"] != mode or data["channel"] != channel or data["tvb2_active"] != bool(vb)
            or (data["render_width"], data["render_height"]) != (960, 540)):
        raise ValueError(f"Path, scene or camera mismatch in {path}")
    image = read(path)
    if image.shape != (540, 960, 3):
        raise ValueError(f"Unexpected resolution for {path}")
    return image


def diffuse_mask(load):
    z = load("ViewDepth")[:, :, 0]
    n = load("Normal") * 2 - 1
    mask = ((z > 0) & (load("Transmission")[:, :, 0] < 0.01)
            & (load("Metallic")[:, :, 0] < 0.05) & (load("Roughness")[:, :, 0] >= 0.55)
            & (load("F0").max(axis=2) <= 0.08) & (load("Emission").max(axis=2) <= 1e-5))
    # Exclude boundaries where the jittered beauty frame could sample another
    # object. Use the same footprint for both modes, independent of brightness.
    stable = mask.copy()
    for axis in (0, 1):
        for offset in (-1, 1):
            stable &= np.roll(mask, offset, axis=axis)
            stable &= np.abs(z - np.roll(z, offset, axis=axis)) < 0.02 * z
            stable &= np.sum(n * np.roll(n, offset, axis=axis), axis=2) > 0.96
    stable[[0, -1]] = False
    stable[:, [0, -1]] = False
    return stable


def compare(signals, beauty, reference_path):
    ref = manifest(reference_path)
    if not ref["converged"] or ref["spp"] < 256:
        raise ValueError("Expected a completed reference with at least 256 samples per pixel")
    target = registered(reference_path, ref, "PathTracing", 0, "Beauty") @ LUMA
    result = {}
    for vb in (0, 1):
        mask = np.ones(target.shape, dtype=bool)
        images, terms = {}, {}
        for mode in ("DiagnosticRaster", "HybridRT"):
            def load(key, mode=mode, vb=vb):
                folder = beauty if key == "Beauty" else signals
                return registered(folder / f"{mode}-{vb}-{key}.exr", ref, mode, vb, key)

            mask &= diffuse_mask(load)
            images[mode] = load("Beauty") @ LUMA
            terms[mode] = {key: load(key) @ LUMA for key in LIGHTS}
        for name, region in REGIONS.items():
            selection = mask[region] & (target[region] > 1e-5)
            count = int(selection.sum())
            row = result[f"{name}-{vb}"] = dict(pixels=count, total_pixels=int(selection.size))
            # Keep a separate unrestricted breakdown, including glossy and
            # transmitting surfaces. Never use it for the diffuse EV check.
            row["region_raw_mean_y"] = {
                mode: {k: float(y[region].mean()) for k, y in channels.items()}
                for mode, channels in terms.items()
            }
            if count < 64:
                row["status"] = "insufficient coverage"
                continue
            reference = float(np.median(target[region][selection]))
            values = {mode: float(np.median(y[region][selection])) for mode, y in images.items()}
            row["median_y"] = dict(PathTracing=reference, **values)
            if min(values.values()) <= 0:
                row["status"] = "nonpositive median"
                continue
            row["raster_minus_hybrid_ev"] = float(np.log2(values["DiagnosticRaster"] / values["HybridRT"]))
            row["within_0_3_ev"] = abs(row["raster_minus_hybrid_ev"]) <= 0.3
            row["relative_to_pt_ev"] = {mode: float(np.log2(y / reference)) for mode, y in values.items()}
            row["raw_mean_y"] = {mode: {k: float(y[region][selection].mean()) for k, y in channels.items()}
                                 for mode, channels in terms.items()}
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("signals", type=Path, help="frontier_quality.py capture directory")
    parser.add_argument("beauty", type=Path, help="frontier_switch.py capture directory")
    parser.add_argument("reference", type=Path, help="matching PathTracing EXR")
    parser.add_argument("--output", type=Path, help="Write the JSON report to this file")
    args = parser.parse_args()
    report = json.dumps(compare(args.signals, args.beauty, args.reference), indent=2, allow_nan=False)
    if args.output:
        args.output.write_text(report, encoding="utf-8")
    else:
        print(report)
