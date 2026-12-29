"""Profile the frozen Bistro workload. No reduced-resolution or adaptive substitute."""
import argparse
import json
import os
from pathlib import Path
import re

import numpy as np

from frontier_fixtures import save
from frontier_lab import Lab, require
from frontier_quality_suite import digest
from frontier_wavefront import lines

WARM = 120
COUNT = 600
SEEDS = (4111, 12345, 9957)


def audit(log, meta, seed):
    require(meta["rt_seed"] == seed and meta["rt_frames"] == WARM+COUNT+4 and
            meta["mode"] == "HybridRT" and meta["tvb2_active"] and meta["cycles_lights"] and
            meta["max_bounces"] == 3 and meta["rays_per_lobe"] == 4 and
            meta["rt_frame_ms"] == 0 and not meta["rt_motion"] and meta["denoised"] and
            meta["denoiser"] == "MTL4FXTemporalDenoisedScaler" and meta["scene_uploads"] == 1 and
            (meta["width"],meta["height"],meta["render_width"],meta["render_height"]) ==
            (960,540,960,540), "benchmark budget changed")
    rows = lines(log, "FrontierBudget")
    require([int(r["graph"]) for r in rows] == list(range(1, WARM+COUNT+5)), "missing graph")
    require(all(r["rays"] == "4" and float(r["scale"]) == 1 and r["missing"] == "0" and
                r["status"] == "disabled" for r in rows), "dynamic budget or missing timer")
    times = np.array([float(r["gpu_ms"]) for r in rows])
    require(np.isfinite(times).all() and min(times)>0, "invalid graph time")
    peak = {}
    for name, label in (("rss", "maximum resident set size"), ("footprint", "peak memory footprint")):
        match = re.search(r"(\d+)\s+"+label, log)
        require(match and int(match[1])>0, "missing "+label)
        peak[name] = int(match[1])
    allocated = [int(r["allocated_bytes"]) for r in rows]
    require(min(allocated)>0, "missing device allocation data")
    return dict(seed=seed, p95=float(np.percentile(times[WARM:WARM+COUNT],95)),
                device=max(allocated), **peak)


def compare(before, after):
    require(len(before)==len(after)==3 and
            all(a["seed"]==b["seed"]==seed for a,b,seed in zip(before,after,SEEDS)),
            "missing paired runs")
    return [{key:(b[key]-a[key])/a[key] for key in ("p95","device","rss","footprint")}
            for a,b in zip(before,after)]


def verify_inputs(folder, expected):
    manifest = folder/"inputs.json"
    require(digest(manifest) == expected, "changed scene manifest")
    entries = json.loads(manifest.read_text())
    require("west.gltf" in entries, "missing benchmark scene")
    for key, value in entries.items():
        require(digest(folder/key) == value, "changed input "+key)


def run(root, viewer, output):
    for key in ("MTL_DEBUG_LAYER","MTL_SHADER_VALIDATION","MGIP_FRONTIER_TIMELINE",
                "MGIP_FRONTIER_QUEUE_TRACE","MGIP_FRONTIER_BANDS","MGIP_VB2_SERIAL"):
        require(not os.getenv(key), "profiling environment "+key)
    output.mkdir(parents=True,exist_ok=False)
    base = root/"Q05/base/metrics.json"
    frozen = json.loads(base.read_text())
    require(base.with_suffix(".sha256").read_text().strip()==digest(base) and
            frozen["viewer"]==digest(root/"Q02/MGIPViewer"), "wrong baseline binary")
    scenes = root/"Q03/scene"
    verify_inputs(scenes, frozen["inputs"])
    builds = dict(before=root/"Q02/MGIPViewer",after=viewer)
    report = dict(before=[],after=[],inputs=frozen["inputs"],builds={k:digest(v) for k,v in builds.items()})
    for i, seed in enumerate(SEEDS):
        for k in (("before","after") if i%2==0 else ("after","before")):
            folder = output/f"{k}-{i}"
            lab = Lab(builds[k],folder,size=(960,540),scenes=scenes)
            lab.env["FRONTIER_MEASURE_PROCESS"]="1"
            _, meta = lab.run("west","trial",rt_samples=4,rt_bounces=3,rt_motion=0,
                              rt_frames=WARM+COUNT+4,rt_seed=seed,tvb2=1,cycles_lights=1)
            report[k].append(audit((folder/"trial/render.log").read_text(),meta,seed))
            save(output/"timings.json",report)
    verify_inputs(scenes, frozen["inputs"])
    require(all(digest(v)==report["builds"][k] for k,v in builds.items()), "binary changed")
    report["growth"] = compare(report["before"],report["after"])
    save(output/"timings.json",report)
    require(all(max(g.values()) <= .1 for g in report["growth"]), "performance regression")


if __name__=="__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    for arg in ("root","viewer","output"):
        cli.add_argument(arg,type=Path)
    run(**vars(cli.parse_args()))
