"""F02, Sponza. Compare stock, exact resident and bounded dynamic lighting."""
import argparse
import os
from pathlib import Path

import numpy as np

from frontier_fixtures import save
from frontier_geometry import command
from frontier_lab import Lab, compare_views, heatmap, pixels, read, require, validation_errors
from frontier_lod import Directory
from frontier_performance import WARM, COUNT, SEEDS, FIXED, LIMITS, GOAL
from frontier_performance_report import trial, profile, local_detail
from frontier_wavefront import lines

MIB = 1 << 20
MODES = {
    "stock": {},
    "full": dict(vg_lod_px=0, vg_geometry_mb=0, vt_mb=0, vg_resident_mb=0),
    "limited": dict(vg_lod_px=2, vg_geometry_mb=21, vt_mb=96, vg_resident_mb=640),
}
OPTIONS = dict(geometry_cut="stream", vt_stream=1, vt_storage="Atlas", frustum=1, occlusion=1)


def capture(args):
    for key in ("MTL_DEBUG_LAYER", "MTL_SHADER_VALIDATION", "MGIP_FRONTIER_TIMELINE",
                "MGIP_FRONTIER_TRACE_NO_TIMESTAMPS", "MGIP_FRONTIER_NO_FEEDBACK", "MGIP_VB2_SERIAL"):
        require(not os.getenv(key), "remove "+key+" before profiling")
    root = args.root
    lab = Lab(args.viewer, root, (960, 540), args.scene.parent)
    pair = root/"sponza.fscene", root/"sponza.fvg"
    stats = command(lab.viewer, args.scene, "--build-geometry", pair[1], "--scene-data", pair[0])
    spec = dict(warm=WARM, frames=COUNT, limits=LIMITS, seeds=list(SEEDS), fixed=FIXED, modes=MODES,
                options=OPTIONS, archive=stats)
    save(root/"protocol.json", spec)
    lab.env["FRONTIER_MEASURE_PROCESS"] = "1"
    lab.env["MGIP_FRONTIER_STREAM_TRACE"] = "1"

    def record(mode, name, seed, count):
        options = {} if mode == "stock" else dict(OPTIONS, geometry=pair, **MODES[mode])
        print("recording", name, flush=True)
        lab.run(args.scene.stem, name, **FIXED, rt_frames=count, rt_seed=seed, rt_frame_ms=GOAL, **options)

    # Rotate order to avoid making one case the only cold run.
    for i, seed in enumerate(SEEDS):
        order = list(MODES)
        for label in order[i:]+order[:i]:
            record(label, f"dynamic-{label}-{i}", seed, WARM+COUNT+4)
    lab.env.pop("FRONTIER_MEASURE_PROCESS")
    lab.env["MGIP_FRONTIER_TIMELINE"] = "1"
    for label in MODES:
        record(label, "trace-"+label, SEEDS[0], WARM+32)


def verify_residency(mode, info, layout):
    s, q, v, m = (info[k] for k in ("stream", "residency", "vt", "memory"))
    r = s["rt"]
    layout.coverage(s)
    c = s["culling"]
    require(c["frame"] == s["frame"] and c["token"] > 0 and c["input"] == s["selected"] and
            c["input"]==c["visible"]+c["frustum"]+c["occlusion"],"stale culling result")
    require(q["frames"] == s["frame"] == WARM+COUNT+4 and r["pages"] == s["pages"] and
            r["version"] == s["version"] and s["ready"] and not r["pending"] and
            not (m["failures"] or r["failures"] or s["failed"] or s["pending_geometry"] or
                 s["admission"]["conflicts"]), mode+" missing data or torn mapping")
    if mode == "full":
        require(s["pages"] == layout.leaves and q["status"] == "unlimited" and
                v["active_slots"] == sum(v["slot_limits"]) and not v["last_misses"],
                "reference lost full detail")
    else:
        caps = MODES[mode]
        require(s["arena"] <= caps["vg_geometry_mb"]*MIB and v["allocated"] <= caps["vt_mb"]*MIB and
                q["budget"] == caps["vg_resident_mb"]*MIB and q["status"] == "within" and
                q["peak"] <= q["budget"] and not q["over_frames"], "joint budget exceeded")
        require(v["uploads"] > 0 and s["admission"]["last_denied"] > 0 and
                len(layout.roots) < s["selected"] < len(layout.leaves), "missing contention")
    return dict(triangles=s["triangles"], pages=s["selected"], geometry=s["bytes"],
                builds=r["builds"], blas=r["blas_bytes"], tlas_updates=r["publishes"],
                textures=v["active_slots"], texture_misses=v["last_misses"], vt_uploads=v["uploads"],
                vt_replacements=v["evictions"], charged=q["charged"], peak=q["peak"],
                physical=m["tracked"]["physical"], physical_peak=m["tracked"]["peak"],
                sampled_device_peak=m["device_peak"])


def evaluate(root):
    spec = read(root/"protocol.json")
    require(spec["limits"] == LIMITS and spec["seeds"] == list(SEEDS) and
            spec["modes"] == MODES and spec["fixed"] == FIXED and spec["options"] == OPTIONS and
            spec["warm"] == WARM and spec["frames"] == COUNT, "wrong protocol")
    layout = Directory(root/"sponza.fvg")
    out = dict(runs={}, comparisons=[], profiles={}, issues=[])
    assets = {}
    for i in range(len(SEEDS)):
        images, metas = {}, {}
        for label in MODES:
            name = f"dynamic-{label}-{i}"
            path = root/name
            log = (path/"render.log").read_text()
            problems = validation_errors(log, {})
            require(not problems, name+str(problems[:2]))
            inputs = read(path/"request.json")["inputs"]
            group = "plain" if label == "stock" else "stream"
            require(inputs == assets.setdefault(group, inputs), "asset change")
            meta = metas[label] = read(path/"image.pfm.json")
            require(meta["async_visibility"] and meta["channel"] == "Beauty", "visibility or output route")
            # Reuse all P03 checks, including GPU IDs, ray/guide/reuse
            # activity, memory, resolution changes and histogram totals.
            row = trial(root, name, spec)
            row["resize_wait_ms"] = [float(x["wait_ms"]) for x in lines(log, "FrontierResize")]
            if meta["backend"] == "metal":
                require(len(row["resize_wait_ms"]) >= len(row["switches"])-1, "unmeasured resize")
            if label != "stock":
                row["stream"] = verify_residency(label, meta, layout)
            images[label] = [pixels(path/("image."+kind)) for kind in ("pfm", "png")]
            print(name, row["graph_ms"], row["peak_sampled_device_bytes"], flush=True)
            out["runs"][name] = row
            save(root/"report.json", out)
        for a, b in (("stock", "full"), ("full", "limited"), ("stock", "limited")):
            left, right = metas[a], metas[b]
            compare_views(left, right, ("rt_seed", "rays_per_lobe", "channel", "max_bounces", "denoiser",
                                        "color_space", "primitives", "materials"))
            require(out["runs"][f"dynamic-{a}-{i}"]["resolution"] ==
                    out["runs"][f"dynamic-{b}-{i}"]["resolution"], "unequal steady-state internal sizes")
            pair = dict(first=a, second=b, seed=left["rt_seed"])
            for j, kind in enumerate(("hdr", "display")):
                x, y = images[a][j], images[b][j]
                pair[kind] = heatmap(root, f"{a}-{b}-{i}-{kind}", y, x)
                pair[kind]["lost_bright"] = float(((y.max(-1)<.001) & (x.max(-1)>.1)).mean())
                if pair[kind]["mae"] >= LIMITS[f"max_fixed_dynamic_{kind}_mae"] or pair[kind]["lost_bright"] > .002:
                    out["issues"].append((a, b, i, kind))
                if kind == "display":
                    pair["regions"] = local_detail((x, y))
            out["comparisons"].append(pair)
        resident, limited = [out["runs"][f"dynamic-{label}-{i}"] for label in ("full", "limited")]
        require(limited["peak_sampled_device_bytes"] < resident["peak_sampled_device_bytes"] and
                all(limited["stream"][k] < resident["stream"][k] for k in
                    ("charged", "physical_peak", "geometry", "blas", "textures", "triangles")),
                "no residency reduction")
        save(root/"report.json", out)
    for label in MODES:
        out["profiles"][label] = profile(root/("trace-"+label), WARM)
    save(root/"report.json", out)
    require(not out["issues"], "quality regression "+str(out["issues"]))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("root", type=Path)
    parser.add_argument("--scene", type=Path, default=Path("out/sponza/camera.gltf"))
    parser.add_argument("--report-only", action="store_true")
    options = parser.parse_args()
    if not options.report_only:
        capture(options)
    evaluate(options.root)
