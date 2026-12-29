"""Compare path noise with fixed coverage, scene, streams and path budget."""
from argparse import ArgumentParser
from hashlib import sha256
from pathlib import Path

import numpy as np

from frontier_cache import chambers
from frontier_fixtures import generate, camera, save
from frontier_lab import Lab, require
from frontier_quality_suite import digest


def statistics(images):
    """Measure variance over seed runs before and after temporal integration."""
    values = np.stack(images)
    require(len(images) >= 2 and np.isfinite(values).all() and values.min() >= 0 and
            np.all(values.mean(axis=(1, 2, 3, 4)) > 0), "no usable signal")
    require(len({sha256(run).digest() for run in values}) == len(images),
            "duplicate random streams")
    # For two runs the unbiased variance is half the squared difference.
    return dict(mean=float(values.mean()),
                single=float(values.var(axis=0, ddof=1).mean()),
                integrated=float(values.mean(axis=1).var(axis=0, ddof=1).mean()))


def run(before, after, output, extended=False):
    seeds=(31,103,*range(14)) if extended else (31,103)
    scenes=output/"scenes"
    scenes.mkdir(parents=True,exist_ok=False)
    generate(scenes)
    chambers(scenes)
    report=dict(seeds=seeds,failures=[],before=digest(before),after=digest(after),cases={})
    for scene,channel in (("window","IndirectDiffuse"),("chambers","IndirectDiffuse"),
                          ("mirror","DirectSpecular")):
        case=report["cases"][scene]={}
        for label,viewer in (("before",before),("after",after)):
            lab=Lab(viewer,output/label,(160,90),scenes=scenes)
            images=[]
            for seed in seeds:
                key=f"{scene}-{seed}"
                results=lab.run(scene,key,sequence=[dict(camera=camera((0,0,6)))]*32,
                       rt_frames=1,rt_samples=4,rt_motion=0,rt_bounces=3,
                       cycles_lights=1,rt_seed=seed,rt_view=channel)
                require(len(results)==32 and all(m["channel"]==channel and not m["denoised"]
                        and m["rt_seed"]==seed and m["rays_per_lobe"]==4
                        and m["max_bounces"]==3 for _,m in results),"sample budget mismatch")
                images.append(np.asarray([a for a,_ in results],dtype=float))
            case[label]=statistics(images)
        case["relative"]={k:case["after"][k]/case["before"][k] for k in case["before"]}
        if abs(case["relative"]["mean"]-1)>.05 or case["relative"]["integrated"]>=1:
            report["failures"].append(scene)
        save(output/"sampling.json",report)
    require(not report["failures"],str(report["failures"]))


if __name__=="__main__":
    cli=ArgumentParser(description=__doc__)
    for arg in ("before","after","output"):
        cli.add_argument(arg,type=Path)
    cli.add_argument("--extended",action="store_true")
    run(**vars(cli.parse_args()))
