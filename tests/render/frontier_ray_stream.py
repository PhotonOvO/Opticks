"""GPU publication of incremental BLAS/TLAS, failure and memory-pressure recovery."""
import argparse
import os
from pathlib import Path

import numpy as np

from frontier_fixtures import camera
from frontier_geometry import command
from frontier_lab import Lab, require, save, heatmap
from frontier_lod import Directory, lit_patches, poses


def check_stream(frames, layout, *, expect_failure=False):
    prev = None
    counters = []
    for i, (rgb, info) in enumerate(frames):
        s = info["stream"]
        r = s["rt"]
        layout.coverage(s)
        require(s["pages"] == r["pages"] and s["version"] == r["version"] and
                s["triangles"] == r["triangles"] and r["active"] == s["selected"] and
                r["instances"] == r["materials"] == len(r["source_page"]) == len(r["source_draw"]),
                f"torn scene at {i}")
        require(sorted(r["source_page"]) == s["pages"], "page without material")
        require(all(layout.pages[p][3] == d for d, p in zip(r["source_draw"], r["source_page"])),
                "material draw mismatch")
        require(r["tlas"] and r["tlas_bytes"] and r["active"] >= r["roots"] and
                r["builds"] >= r["active"] and 0 < r["max_batch"] <= 256 and
                r["pinned"] <= r["blas_bytes"] and s["failed"] == 0, "invalid proxy or batch")
        require(r["failures"] <= int(expect_failure) and r["retired"] <= r["detached"] ==
                r["publishes"]-1 == s["version"]-1, f"version lifetime at {i}: {r['error']}")
        if prev:
            old = prev["rt"]
            require((s["pages"] != prev["pages"]) == (r["serial"] != old["serial"]) ==
                    (s["version"] > prev["version"]), "partial version switch")
            if old["serial"] == r["serial"]:
                require(old["tlas"] == r["tlas"], "changed active AS during build")
            if r["failures"] > old["failures"]:
                require(old["serial"] == r["serial"], "failed candidate published")
        counters.append({k:v for k,v in r.items() if not isinstance(v, list)})
        prev = s
    last = counters[-1]
    if last["compaction"]:
        require(last["compacted"] and last["saved"] > 0, "no actual compaction")
    require(not last["pending"] and last["retired"] == last["detached"] and not prev["pending"]
            and prev["ready"] and last["reused"] > 0, "not settled or old TLAS not reclaimed")
    return counters


def run(viewer, root):
    os.environ["MGIP_FRONTIER_STREAM_TRACE"] = "1"
    model = lit_patches(root/"fixtures")
    lab = Lab(viewer, root, (193,109), model.parent)
    data, meta = root/"test.fvg", root/"test.fscene"
    stats = command(viewer,model,"--build-geometry",data,"--scene-data",meta)
    layout = Directory(data)
    report = dict(archive=stats, runs={}, comparisons={})
    opts = dict(geometry=(meta,data),geometry_cut="stream",vg_lod_px=6,frustum=1,occlusion=1,
                atlas=1,pt_sky=.3)
    here = dict(camera=camera((0,0,6),(0,0,0)))
    travel, stops = poses(True,40)
    # Continuous movement to 1.5 and back crosses distinct intermediate
    # cuts in opposite directions. Also replay a complete hot A/B/A loop.
    travel += [travel[stops[1]]]*40 + [here]*40
    for mode in ("PathTracing","HybridRT"):
        params = (dict(pt_aov="Albedo",pt_samples=1) if mode=="PathTracing" else
                  dict(rt_view="Albedo",rt_frames=1,rt_samples=1,rt_denoise=0))
        def render(name, seq, fail="", **args):
            label = mode + "-" + name
            if fail:
                lab.env["MGIP_FRONTIER_FAIL_"+fail] = "1"
            frames = lab.run(model.stem, label, mode, sequence=seq, **(opts | params | args))
            if fail:
                del lab.env["MGIP_FRONTIER_FAIL_"+fail]
            rows = report["runs"][label] = check_stream(frames,layout,expect_failure=bool(fail))
            require(all(rgb.std() > .01 for rgb, _ in frames), "empty frame")
            last = rows[-1]
            save(root/"ray-stream.json",report)
            print(label,last["builds"],last["compacted"],last["saved"],last["reused"],
                  last["retired"],last["pressure"],last["failures"],flush=True)
            return frames, rows

        trip, rows = render("move", travel)
        root_image = trip[0][0]
        steady = trip[stops[0]][0]
        require(rows[0]["active"] == stats["roots"] and rows[stops[0]]["active"] > stats["roots"] and
                rows[stops[1]]["active"] == stats["roots"] and
                rows[-1]["builds"] <= stats["pages"] and rows[-1]["retired"] >= 5,
                "missing incremental LOD or redundant BLAS build")
        counts = trip[-1][1]["stream"]["rt"]["build_counts"]
        require(rows[stops[-1]]["builds"] == rows[-1]["builds"] == sum(counts) and
                max(counts) == 1 and not rows[-1]["rebuilt"], "revisit rebuilt unchanged BLAS")
        require(float(np.max(np.abs(root_image-steady))) > .01, "proxy indistinguishable from detail")
        for fault in ("BLAS","TLAS"):
            frames, rows = render(fault,[here]*48,fail=fault)
            j = next(i for i,r in enumerate(rows) if r["failures"])
            require("Injected" in rows[j]["error"] and rows[j]["active"] == stats["roots"] and
                    rows[-1]["active"] > stats["roots"] and rows[-1]["serial"] > rows[j]["serial"],
                    "missing fault or retry")
            require(np.array_equal(frames[j][0],root_image) and np.array_equal(frames[-1][0],steady),
                    "corrupt fault or retry image")
        tiny = (rows[0]["pinned"]-64)/1048576
        frames, rows = render("shrink", [here]*40+[dict(here,vg_blas_mb=tiny)]*14+[here]*40)
        require(rows[39]["active"] > stats["roots"] and rows[53]["active"] == stats["roots"] and
                rows[53]["evicted"] > 0 and rows[53]["pressure"] and
                rows[53]["blas_bytes"] == rows[53]["pinned"] > rows[53]["budget"] and
                rows[-1]["active"] == rows[39]["active"] and rows[-1]["builds"] > rows[53]["builds"],
                "pressure path missing")
        for j,b in [(39,steady),(53,root_image),(93,steady)]:
            require(np.array_equal(frames[j][0],b),"pressure changed valid proxy")
        frames, rows = render("leaves", [here]*42,vg_lod_px=0)
        require(frames[-1][1]["stream"]["pages"] == layout.leaves, "cold leaf pages never ready")
        source, _ = lab.run(model.stem,mode+"-source",mode,sequence=[here],pt_sky=.3,**params)[0]
        error = heatmap(root,mode+"-leaf-error",frames[-1][0],source)
        report["comparisons"][mode] = error
        require(error["mae"] < .0001, "full-detail reference mismatch")

    # Each request must finish exactly one reference estimate. Pause a new
    # geometry version in the middle, then compare the settled raw result
    # against a fresh estimate using the same seed, schedule and pages.
    # A cold initial estimate can finish before a TLAS is ready. Make
    # several real camera moves to keep dispatches active during the build.
    moving = [dict(camera=camera((x/10,0,6),(0,0,0))) for x in range(6)]
    frames = lab.run("terrain","estimate","PathTracing",sequence=moving+[here]*18,**(opts | dict(
        vg_lod_px=0,pt_bounces=2,pt_samples=8,pt_block=1,pt_seed=452)))
    rows = report["runs"]["estimate"] = check_stream(frames,layout)
    require(all(m["spp"]==8 and m["converged"] for _,m in frames) and rows[-1]["frozen"]>0,
            "PT estimate was not isolated")
    require(frames[-1][1]["stream"]["pages"] == layout.leaves and
            np.array_equal(frames[-1][0],frames[-2][0]), "unstable PT estimate")
    reference, _ = lab.run("terrain","estimate-source","PathTracing",sequence=[here],pt_sky=.3,
                           pt_bounces=2,pt_samples=8,pt_block=1,pt_seed=452)[0]
    report["estimate"] = heatmap(root,"estimate-leaf-error",frames[-1][0],reference)
    require(report["estimate"]["mae"] < .0001, "PT mixed geometry versions")
    save(root/"ray-stream.json",report)


if __name__ == "__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer",type=Path)
    parser.add_argument("root",type=Path)
    args=parser.parse_args()
    run(args.viewer,args.root)
