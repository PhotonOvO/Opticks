"""F02. Repeat fly-throughs in one live geometry, texture and ray scene."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import camera, save
from frontier_joint_budget import MIB, audit, config, prepare
from frontier_lab import compare_views, heatmap, require, validation_errors
from frontier_performance_report import percentiles

# Fixed before the long runs. Evaluate the global image and missing bright
# pixels at each stop, and report the entire motion interval separately.
LIMITS = dict(albedo_mae=.01, lost_bright_fraction=.002, tracked_peak_mib=96,
              tracked_drift_mib=1, device_drift_mib=2)
HOLD, LAPS = 40, 4
STOPS = [
    ("overview", (0, 0, 6), (0, 0, 0)),
    ("distant", (0, 0, 29), (0, 0, 0)),
    ("near", (1, 1, 1.85), (1.1, 1, 0)),
    ("occluded", (0, 0, 5), (0, 0, 0)),
    ("cut", (.9, -1, 1.6), (1.1, -1, 0)),
    ("return", (0, 0, 6), (0, 0, 0)),
]


def trajectory():
    path, stops = [], []
    for lap in range(LAPS):
        for j, (name, eye, at) in enumerate(STOPS):
            block = name == "occluded"
            if j in (1, 2):
                # Continuous motion followed by a jump across the scene.
                for t in np.linspace(0, 1, 10)[1:-1]:
                    def mix(old, new):
                        return np.multiply(old, 1-t)+np.multiply(new, t)
                    path.append(dict(camera=camera(mix(STOPS[j-1][1], eye), mix(STOPS[j-1][2], at))))
            pose = dict(camera=camera(eye, at))
            path.append(dict(pose, cut=name in ("occluded", "cut"),
                             translations=[dict(node=2, xyz=[0, 0, 1.75] if block else [1.125, -1.125, 0])],
                             deformations=[dict(node=1, stretch=[1.13 if block else 1, 1, 1])]))
            path.extend([pose]*(HOLD-1))
            stops.append((lap, name, len(path)-1))
    return path, stops


def analyze(lab, frames, stops, kind, layout, mips):
    full = kind == "full"
    rows, samples, laps = [], [], []
    leaves = {i for i in layout.leaves if layout.pages[i][3] == 0}
    events = ("geometry_evictions", "vt_evictions", "as_evictions", "builds", "copies", "uploads")
    issues = validation_errors((lab.root/kind/"render.log").read_text(), lab.env)
    require(not issues, f"{kind} runtime error {issues[:3]}")
    for i, (image, meta) in enumerate(frames):
        s, v, q = meta["stream"], meta["vt"], meta["residency"]
        r = s["rt"]
        require(q["frames"] == s["frame"] == i+1 and q["status"] == "within" and
                q["charged"] <= q["budget"] and s["pose"] == r["pose"] and
                meta["rt_reuse"] == 2 and meta["rt_cache"] and meta["rt_guiding"] and
                meta["rt_wavefront"] and meta["async_visibility"], f"{kind} wrong route {i}")
        require(image.std() > .01 and leaves.issubset(s["pages"]) and s["promotions"] == 1 and
                not s["failed"] and not r["failures"], f"{kind} bad dynamic page {i}")
        c = s["culling"]
        require(c["frame"]==i+1 and c["input"]==s["selected"] and
                c["visible"]+c["frustum"]+c["occlusion"]==c["input"] and
                c["token"]>(rows[-1]["cull_token"] if rows else 0), f"{kind} stale culling {i}")
        row = audit(meta, layout, mips)
        row.update(frame=i, ms=meta["frame_ms"], geom_wait=s["pending_geometry"],
                   as_wait=r["pending"], ready=s["ready"], refits=r["refits"], blas_refits=r["blas_refits"],
                   revisits=v["revisits"], rebuilt=r["rebuilt"], pressure=s["pressure"],
                   deleted=r["retired"], detached=r["detached"], changed=s["changes"],
                   occluded=c["occlusion"],cull_token=c["token"])
        rows.append(row)
    save(lab.root/(kind+"-frames.json"), rows)
    for lap, name, i in stops:
        row = rows[i]
        tail = rows[i-7:i+1]
        require(all(r["ready"] and not r["geom_wait"] and not r["as_wait"] for r in tail),
                f"{kind} unfinished cut at {i}")
        for key in ("geometry", "pages", "pressure", "tlas", "builds", "copies", "as_evictions",
                    "geometry_evictions"):
            require(len({r[key] for r in tail}) == 1, f"{kind} churn {key} at {i}")
        if name == "occluded":
            require(any((r["occluded"] or 0) > 0 for r in tail), f"{kind} no Hi-Z rejection at {i}")
        if name in ("overview", "return"):
            require(not row["vt_misses"] and not row["pending"], f"{kind} late home pages {i}")
        s = frames[i][1]["stream"]
        require(not full or s["pages"] == layout.leaves, f"reference lost detail at {i}")
        require(row["deleted"] == row["detached"], f"old TLAS still in use at {i}")
        samples.append(dict(lap=lap, stop=name, **row))
        if name != "return":
            continue
        if laps:
            for key in events if not full else ("refits",):
                require(row[key] > laps[-1][key], f"{kind} stopped {key} in lap {lap}")
            if not full:
                require(row["revisits"] > laps[-1]["revisits"] and row["rebuilt"] > laps[-1]["rebuilt"],
                        "missing return uploads or BLAS builds")
        laps.append(row)
    require(row["blas_refits"] == len(leaves)*row["refits"] and row["refits"] == len(stops)-1,
            f"{kind} dynamic BLAS count")
    require(full or (min(r["pages"] for r in samples) < max(r["pages"] for r in samples) and
                     max(r["vt_pressure"] for r in samples) > 0 and max(r["denied"] for r in samples) > 0),
            "no pressure or refinement")
    # Exclude the first traversal from endpoint/peak drift. Check equal
    # views at the same lap phase, not the valley of one vs another's peak.
    spans = {}
    for key, bound in (("actual", LIMITS["tracked_drift_mib"]), ("device", LIMITS["device_drift_mib"])):
        per_lap = [max(r[key] for r in rows[a["frame"]+1:b["frame"]+1]) for a, b in zip(laps, laps[1:])]
        end = [r[key] for r in laps]
        require(max(end)-min(end) <= bound*MIB and max(per_lap)-min(per_lap) <= bound*MIB,
                f"{kind} {key} growth {end} {per_lap}")
        spans[key] = dict(end=end, warm_peaks=per_lap)
    peak = frames[-1][1]["memory"]["tracked"]["peak"]
    ceiling = LIMITS["tracked_peak_mib"] if meta["backend"] == "metal" else 256
    require(peak <= ceiling*MIB, f"{kind} peak {peak}")
    return dict(peak=peak, memory=spans, stops=samples, frames=len(rows),
                host_ms=percentiles([r["ms"] for r in rows]), last=rows[-1])



def run(viewer, root):
    lab, pair, layout, report = prepare(viewer, root)
    path, stops = trajectory()
    common = config(pair)
    # Use the same camera and evaluated transforms in both trials.
    # Only the LOD and pool budgets differ.
    full = dict(vg_lod_px=0, vg_resident_mb=128)
    limited = dict(vg_lod_px=4, vg_resident_mb=52.4, vg_geometry_mb=1.1, vt_mb=1.6)
    report.update(limits=LIMITS, laps=LAPS, hold=HOLD, full=full, limited=limited)
    save(root/"protocol.json", report)
    frames, results = {}, {}
    for kind, opts in (("full", full), ("limited", limited)):
        data = lab.run("terrain", kind, sequence=path, **(common | opts))
        results[kind] = analyze(lab, data, stops, kind, layout, report["mips"])
        print(kind, results[kind]["last"], flush=True)
        save(root/"travel.json", results)
        # Save just the data required for the comparison; mesh and VT
        # traces for the complete trial are available in the sidecars.
        frames[kind] = [(x, {k: v for k, v in m.items() if k not in ("stream", "vt", "memory")})
                        for x, m in data]
        del data
    require(results["limited"]["peak"] < results["full"]["peak"], "no memory reduction")
    indices = {j for _, _, j in stops}
    motion, comparisons = [], []
    for i, ((a, left), (b, right)) in enumerate(zip(frames["full"], frames["limited"], strict=True)):
        compare_views(left, right, ("rt_seed", "max_bounces", "ray_bias", "denoiser", "channel"))
        motion.append(float(np.abs(a-b).mean()))
        if i in indices:
            errors = heatmap(root, f"albedo-{i}", b, a)
            lost = float(((b.max(-1)<.001) & (a.max(-1)>.1)).mean())
            comparisons.append(dict(frame=i, lost=lost, **errors))
    results.update(motion=percentiles(motion), comparisons=comparisons)
    save(root/"travel.json", results)
    require(all(x["mae"] < LIMITS["albedo_mae"] and x["lost"] <= LIMITS["lost_bright_fraction"]
                for x in comparisons), "settled quality regression")
    require(np.mean(motion) < LIMITS["albedo_mae"], "motion quality regression")
    print("Albedo", results["motion"], "stops", len(comparisons),
          "max", max(x["mae"] for x in comparisons), flush=True)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("viewer", type=Path)
    cli.add_argument("root", type=Path)
    args = cli.parse_args()
    run(args.viewer, args.root)
