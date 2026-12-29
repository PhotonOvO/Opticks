"""Audit paired native-AA filter captures for the two visibility routes."""
from argparse import ArgumentParser
import json
from pathlib import Path

import numpy as np

from frontier_compare import display
from frontier_fixtures import save
from frontier_lab import require
from frontier_preview import pixels
from frontier_quality_compare import convergence, gates, metrics, protocol, references, load
from frontier_quality_cross import SOURCES
from frontier_quality_suite import VIEWS, digest
from frontier_wavefront import lines


def run(root, vb2, hardware, output):
    baseline = root/"Q05/base/metrics.json"
    frozen = load(baseline)
    require(baseline.with_suffix(".sha256").read_text().strip()==digest(baseline)
            and frozen["protocol"]==json.loads(json.dumps(protocol())), "changed baseline")
    folder = root/"Q03/scene"
    manifest = folder/"inputs.json"
    require(all(digest(folder/k)==v for k,v in load(manifest).items()),"scene changed")
    report = dict(failures=[])
    viewer = load(vb2/"filter.json")["viewer"]
    for path, route, active in ((vb2,"vb2",True),(hardware,"hardware",False)):
        summary = load(path/"filter.json")
        require(summary["viewer"]==viewer and set(summary["views"])==set(VIEWS)|set(SOURCES),
                "incomplete or mismatched captures")
        report["failures"].extend(route+"/"+k for k in summary["failures"])
        row = report[route] = dict(inputs=digest(manifest),viewer=viewer,views={},cross={})
        for name in summary["views"]:
            cross = name in SOURCES
            scene = (root/"F01/scenes"/name if cross else folder)/(name+".gltf")
            (a,b),sources = references(root/("F01/references" if cross else "Q04")/name,scene)
            ref = .5*(a+b)
            base = path/name
            require(load(base/"invocation.json")["viewer"]==viewer, "mixed builds")
            offsets = None
            for mode in ("RawMean","Beauty"):
                directory = base/mode
                m = load(directory/"image.pfm.json")
                require(m["tvb2_active"]==active and m["mode"]=="HybridRT" and
                        m["channel"]==mode and m["denoised"]==(mode=="Beauty") and
                        m["camera"]=="scene" and m["cycles_lights"] and not m["light_edits"]
                        and m["environment_intensity"]==0 and m["rt_seed"]==0
                        and (m["width"],m["height"],m["rt_frames"],m["rays_per_lobe"],
                             m["max_bounces"])==(960,540,32,4,3), "unexpected path or budget")
                jitter = [x["jitter"] for x in lines((directory/"render.log").read_text(),
                                                      "FrontierRT","jitter")]
                require(len(jitter)==32 and len(set(jitter))>=16 and
                        (offsets is None or jitter==offsets),"coverage mismatch")
                offsets = jitter
                rgb = pixels(directory/"image.pfm")
                require(rgb.shape==ref.shape and np.isfinite(rgb).all(),"invalid HDR")
                if cross:
                    y = [.2126,.7152,.0722]
                    err = abs(display(rgb)-display(ref))
                    bias = float((rgb@y).mean()/(ref@y).mean()-1)
                    row["cross"].setdefault(name,{})[mode] = dict(
                        bias=bias, mae=float(err.mean()), p95=float(np.percentile(err,95)))
                    if abs(bias)>.05:
                        report["failures"].append(f"{route}/{name}/{mode}")
                    noise = abs(display(a)-display(b))
                    require(noise.mean()<.025 and np.percentile(noise,95)<.08 and
                            abs((a@y).mean()/(b@y).mean()-1)<=.01, "cross reference noise")
                else:
                    entry = row["views"].setdefault(name,dict(sources=sources))
                    entry["converged"] = convergence(metrics(a,b,name))
                    entry["hybrid" if mode=="Beauty" else "raw"] = metrics(rgb,ref,name)
        row["mean_mae"] = float(np.mean([v["hybrid"]["display_mae"] for v in row["views"].values()]))
        report["failures"].extend(route+"/"+x for x in gates(row,frozen))
        save(output,report)
    require(not report["failures"],str(report["failures"]))


if __name__=="__main__":
    cli = ArgumentParser(description=__doc__)
    for key in ("root","vb2","hardware","output"):
        cli.add_argument(key,type=Path)
    run(**vars(cli.parse_args()))
