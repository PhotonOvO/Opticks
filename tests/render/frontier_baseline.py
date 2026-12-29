"""Validate the complete paired Metal run from docs/frontier-goal.md.

Compare assets, actual paths and raw outputs. Never compare the two different
denoisers as if they implemented the same filter.
"""
import argparse
import json
from pathlib import Path

import numpy as np

from frontier_preview import digest, difference, pixels
from frontier_lab import heatmap

CAMERAS = ("camera0", "camera3", "wallcamera2", "frontier-masked")
LABELS = ("raster", "raster-hw", "pt", "hw", "hybrid", "Normal", "serial", "Normal-hw",
          "Visibility", "IndirectSpecular", "Noisy", "FilteredDiffuse", "FilteredSpecular")


def require(value, message):
    if not value:
        raise ValueError(message)


def read(path):
    return json.loads(path.read_text(encoding="utf8"))


def versions(original, candidate, output, backend):
    """Measure two revisions on one backend and filter. Do not infer cross-GPU parity."""
    require(original.resolve() != candidate.resolve(), "same capture directory")
    output.mkdir(parents=True, exist_ok=False)
    pairs = {}
    filters = set()
    regressions = []
    report = dict(backend=backend, original=str(original), candidate=str(candidate),
                  measurements=pairs, regressions=regressions)
    for camera in CAMERAS:
        for label in LABELS:
            name = f"{camera}-{label}"
            paths = [root / name for root in (original, candidate)]
            records = [read(p.with_suffix(".json")) for p in paths]
            require(all(r["backend"] == backend for r in records), name + " backend")
            left, right = [r["settings"] for r in records]
            if not label.startswith("raster"):
                metadata = [read(p.with_suffix(".pfm.json")) for p in paths]
                for frame, settings in zip(metadata, (left, right)):
                    require(frame["backend"] == backend and frame["camera"] == "scene" and
                            frame["mode"] == ("PathTracing" if label == "pt" else "HybridRT"), name + " mode")
                    for key in ("view_column_major", "projection_column_major", "channel", "denoised"):
                        require(frame[key] == settings[key], name + " stale " + key)
                    require(not frame.get("pt_diagnostic_terms", 0), name + " reference diagnostic")
                    if label != "pt":
                        require(frame["tvb2_active"] == ("tvb2=1" in settings["params"]), name + " visibility")
                        filters.add(frame["denoiser"])
                if label != "pt":
                    # The original build had no configurable Hybrid seed. Its
                    # frame sequence corresponds to the new default stream.
                    require(metadata[1]["rt_seed"] == right["rt_seed"], name + " candidate stream")
                    left.setdefault("rt_seed", 0)
                    require(left["rt_seed"] == metadata[0].get("rt_seed", 0), name + " original stream")
            require(left == right, name + " camera, inputs or settings changed")
            for suffix in ((".png",) if label.startswith("raster") else (".png", ".pfm")):
                files = [p.with_suffix(suffix) for p in paths]
                a, b = [pixels(f) for f in files]
                require(a.shape == b.shape == (540, 960, 3) and np.isfinite(a).all() and
                        np.isfinite(b).all() and a.max() > 0 and b.max() > 0, name + suffix)
                tag = name + suffix
                row = heatmap(output, name + "-" + suffix[1:], a, b)
                row.update(sha256=[digest(f) for f in files], mean=[float(a.mean()), float(b.mean())])
                if label in ("Noisy", "pt", "hw", "hybrid") and suffix == ".pfm":
                    row["lost_bright"] = float(np.mean((b.max(axis=2) < .001) & (a.max(axis=2) > .1)))
                    if row["lost_bright"] > .002:
                        regressions.append(tag)
                pairs[tag] = row
    require(len(filters) == 1 and (backend != "d3d12" or filters == {"REBLUR_DIFFUSE_SPECULAR"}),
            "mixed or missing denoisers")
    report["denoiser"] = filters.pop()
    (output / "versions.json").write_text(json.dumps(report, indent=2, allow_nan=False) + "\n")
    print(len(pairs), "same-backend revision comparisons", backend, report["denoiser"])
    require(not regressions, "new black patches " + str(regressions))


SYSTEM_CASES = ("fixed materials normal normal_bins light_tree gi path combined reconstructed "
                "dynamic inline split guided guided_scaled gpu_lod proxy managed paged pages_vb "
                "pages_hw pt_albedo pt_paged frame_budget transmission_direct transmission_queue "
                "transmission_wave transmission_pt").split()
SCHEDULE_CASES = "fixed cache_only adaptive_unqueued adaptive_only combined".split()


def system_pair(name, before, after, backend):
    """Match A01 metadata with a newer capture without hiding changes in controller decisions."""
    pt = name in ("reference", "pt64", "pt_albedo", "pt_paged", "transmission_pt")
    dynamic = name in ("dynamic", "frame_budget")
    common = {"mode", "pipeline", "scene", "camera", "view_column_major", "projection_column_major",
              "environment_intensity", "environment_yaw_degrees", "max_bounces", "channel", "denoised",
              "denoiser", "color_space", "width", "height", "render_width", "render_height", "backend"}
    required = {"seed", "spp", "target_spp", "converged"} if pt else {
        "tvb2_active", "rt_frames", "rt_adaptive", "rt_cache", "rt_reuse", "rt_wavefront", "rt_motion",
        "rays_per_lobe", "rt_upscale", "rt_resolution_ms", "rt_frame_ms", "rt_budget_ms"}
    sizes = []
    for item in (before, after):
        require(common | required <= item.keys(), name + " incomplete metadata")
        for key in ("view_column_major", "projection_column_major"):
            require(len(item[key]) == 16 and np.isfinite(item[key]).all(), name + " " + key)
        require(item["backend"] == backend and item["camera"] == "scene" and
                item["pipeline"] == "Frontier" and item["mode"] == ("PathTracing" if pt else "HybridRT"),
                name + " backend, camera or path")
        require((item["width"], item["height"]) == (960, 540), name + " output extent")
        if pt:
            require(not item["denoised"] and item["denoiser"] == "none" and
                    not item.get("pt_diagnostic_terms", 0), name + " reference settings")
            if name in ("pt_albedo", "pt_paged"):
                # First-hit AOVs use no progressive Beauty samples.
                require(item["channel"] == "Albedo" and item["spp"] == 0 and item["target_spp"] == 1,
                        name + " first-hit path")
            else:
                samples = 8 if name == "transmission_pt" else 64
                require(item["channel"] == "Beauty" and item["converged"] and
                        item["spp"] == item["target_spp"] == samples, name + " reference path")
        elif backend == "d3d12":
            require(item["denoiser"] == "REBLUR_DIFFUSE_SPECULAR", name + " D3D12 filter")
        size = [item["render_width"], item["render_height"]]
        require(all(0 < n <= m for n, m in zip(size, (960, 540))), name + " internal extent")
        sizes.append(size)
    if not pt:
        require(before.get("rt_seed", 0) == after.get("rt_seed"), name + " stream")
    # The capability script produces the same 0.55 transmission variant
    # under a temporary glTF filename in each process.
    ignore = {"frame_ms"}
    if name.startswith("transmission_"):
        ignore.add("scene")
    if dynamic:
        ignore.update(("render_width", "render_height"))
    for key in before.keys() - ignore:
        require(key in after and before[key] == after[key], name + " changed " + key)
    return dict(mode=before["mode"], channel=before["channel"], denoiser=before["denoiser"],
                render_sizes=sizes, controller=dynamic)


def check_system_rejections(folder, backend):
    cases = [("fixed", "rt_seed", 741), ("fixed", "view_column_major", []),
             ("fixed", "denoiser", "wrong"), ("fixed", "render_width", 481),
             ("dynamic", "rt_resolution_ms", 0), ("frame_budget", "rt_frame_ms", 0),
             ("pt64", "converged", False), ("pt_albedo", "spp", 1),
             ("pt64", "pt_diagnostic_terms", 16)]
    for name, key, value in cases:
        original = read(folder / (name + ".pfm.json"))
        system_pair(name, original, original, backend)
        try:
            system_pair(name, original, dict(original, **{key: value}), backend)
        except ValueError:
            continue
        raise ValueError("accepted changed " + name + " " + key)
    return len(cases)


def system_versions(original, candidate, output, backend, scheduling=None):
    """Audit the existing capability and scheduling runs. No image alignment or exposure changes."""
    require(original.resolve() != candidate.resolve(), "same system capture directory")
    inputs = read(original / "inputs.json")
    require(inputs and inputs == read(candidate / "inputs.json"), "changed system inputs")
    groups = [("capabilities", (original, candidate), "report.json", SYSTEM_CASES, ["pt64"])]
    if scheduling:
        require(scheduling[0].resolve() != scheduling[1].resolve(), "same scheduling directory")
        groups.append(("scheduling", scheduling, "results.json", SCHEDULE_CASES,
                       ["reference", "noisy_regular", "noisy_queued"]))
    output.mkdir(parents=True, exist_ok=False)
    rejected = check_system_rejections(candidate, backend)
    pairs, controls, regressions = {}, {}, []
    for group, paths, filename, cases, extra in groups:
        reports = [read(p / filename) for p in paths]
        for root, report in zip(paths, reports):
            require(set(report) == set(cases) and
                    {f.stem for f in root.glob("*.pfm")} == set(cases + extra),
                    group + " incomplete or mixed captures")
        for name in cases + extra:
            tag = group + "-" + name
            left, right = [r.get(name, {}) for r in reports]
            require(left.get("config") == right.get("config"), tag + " requested settings changed")
            meta = [read(p / (name + ".pfm.json")) for p in paths]
            row = system_pair(name, *meta, backend)
            row["reports"] = [left, right]
            # Different pressure histories are not matched frames, even when
            # their final render sizes happen to coincide.
            if row["controller"]:
                controls[tag] = row
            else:
                pairs[tag] = row
            for kind in ("png", "pfm"):
                files = [root / (name + "." + kind) for root in paths]
                a, b = [pixels(f) for f in files]
                require(a.shape == b.shape == (540, 960, 3) and np.isfinite(a).all() and
                        np.isfinite(b).all() and a.max() > 0 and b.max() > 0, tag + "." + kind)
                metrics = dict(sha256=[digest(f) for f in files], mean=[float(a.mean()), float(b.mean())])
                if not row["controller"]:
                    metrics.update(heatmap(output, tag + "-" + kind, a, b))
                    metrics["lost_bright"] = float(np.mean((b.max(axis=2) < .001) & (a.max(axis=2) > .1)))
                    if kind == "pfm" and row["channel"] in ("Beauty", "Noisy") and metrics["lost_bright"] > .002:
                        regressions.append(tag)
                row[kind] = metrics
    summary = dict(backend=backend, inputs=inputs, images=pairs, controllers=controls,
                   rejected_mutations=rejected, regressions=regressions)
    (output / "systems.json").write_text(json.dumps(summary, indent=2, allow_nan=False) + "\n")
    print(len(pairs), "matched system cases with linear and display images,",
          len(controls), "controllers reported separately", backend)
    require(not regressions, "new black patches " + str(regressions))



def audit(root, reference=None):
    filters = {"metalfx": "MTL4FXTemporalDenoisedScaler", "reblur": "REBLUR_DIFFUSE_SPECULAR"}
    summary = {"cameras": {}, "filters": {}}
    raw = {}
    systems = {}
    for key, denoiser in filters.items():
        views = root / (key + "-views")
        folder = root / (key + "-systems")
        fixtures = read(folder / "inputs.json")
        if reference:
            require(fixtures == read(reference / "metalfx-systems/inputs.json"), "changed system inputs")
        sample_hash = digest(folder / "pt64.pfm")
        if systems:
            require(systems == fixtures and sample_hash == summary["pt64"], "changed PT or inputs")
        systems = fixtures
        summary["pt64"] = sample_hash
        cases = read(folder / "report.json")
        for name in ("fixed", "combined", "guided", "paged", "frame_budget"):
            row = cases[name]
            require((row["backend"], row["denoiser"]) == ("metal", denoiser), (key, name))
            require(row["graph_ms_median"] > 0 and np.isfinite(row["vs_pt"]["mae"]), name)
        summary["filters"][key] = {"cases": len(cases), "previews": 0, "hdr": 0}
        for camera in CAMERAS:
            info = read(views / f"{camera}-pt.json")["settings"]
            if reference:
                require(info == read(reference / "metalfx-views" / f"{camera}-pt.json")["settings"],
                        f"camera or assets changed for {camera}")
            require(info["assets"]["environment"] == fixtures["environment"], camera)
            require(summary["cameras"].setdefault(camera, info) == info, camera)
            modes = set()
            for label in LABELS:
                name = f"{camera}-{label}"
                meta = read(views / (name + ".json"))
                settings = meta["settings"]
                require(meta["backend"] == "metal" and settings["assets"] == info["assets"], name)
                png = pixels(views / (name + ".png"))
                require(png.shape == (540, 960, 3) and png.max() > 0, name)
                summary["filters"][key]["previews"] += 1
                if label.startswith("raster"):
                    require("frontier_mode=DiagnosticRaster" in settings["params"], name)
                    continue
                path = views / (name + ".pfm")
                hdr = read(views / (name + ".pfm.json"))
                mode = hdr["mode"]
                modes.add(mode)
                require(hdr["backend"] == "metal" and hdr["camera"] == "scene", name)
                for field in ("view_column_major", "projection_column_major"):
                    require(np.allclose(info[field], hdr[field], rtol=0, atol=1e-6), name + " " + field)
                if label == "pt":
                    require(mode == "PathTracing" and not hdr["denoised"] and hdr["spp"] == 16, name)
                else:
                    require(mode == "HybridRT" and hdr["denoiser"] == denoiser, name)
                    require(hdr["tvb2_active"] == ("tvb2=1" in settings["params"]), name)
                rgb = pixels(path)
                require(rgb.shape == png.shape and np.isfinite(rgb).all(), name)
                if label in ("pt", "Noisy", "Visibility", "Normal"):
                    fingerprint = digest(path)
                    require(raw.setdefault(name, fingerprint) == fingerprint, name + " raw mismatch")
                summary["filters"][key]["hdr"] += 1
            require(modes == {"PathTracing", "HybridRT"}, camera)
            error = difference(pixels(views / f"{camera}-Normal.pfm"), pixels(views / f"{camera}-serial.pfm"))
            require(error["mae"] <= .0001, error)
    summary["systems_inputs"] = systems
    summary["raw_hashes"] = raw
    (root / "audit.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n")
    print(summary["filters"], summary["pt64"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    parser.add_argument("--reference", type=Path, help="previous run for input verification")
    pair = parser.add_mutually_exclusive_group()
    pair.add_argument("--versions", type=Path, help="same-backend comparison of two preview folders")
    pair.add_argument("--systems", type=Path, help="same-backend comparison of two capability folders")
    parser.add_argument("--scheduling", type=Path, nargs=2, metavar=("ORIGINAL", "CANDIDATE"),
                        help="also compare these scheduling runs with --systems")
    parser.add_argument("--backend", choices=["metal", "d3d12"], default="metal")
    args = parser.parse_args()
    if args.scheduling and not args.systems:
        parser.error("--scheduling needs --systems")
    if args.systems:
        if not args.reference:
            parser.error("--systems needs --reference with the original capabilities")
        system_versions(args.reference, args.run, args.systems, args.backend, args.scheduling)
    elif args.versions:
        if not args.reference:
            parser.error("--versions needs --reference with the original views")
        versions(args.reference, args.run, args.versions, args.backend)
    else:
        audit(args.run, args.reference)
