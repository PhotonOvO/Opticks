"""Measure mesh-light transmission variance before denoising at fixed cost."""
from argparse import ArgumentParser
from pathlib import Path

import numpy as np

from frontier_fixtures import camera, save
from frontier_lab import Lab, require
from frontier_quality_suite import digest


def run(scenes, before, after, output, extended=False):
    output.mkdir(parents=True,exist_ok=False)
    seeds = (173,893,*range(14)) if extended else (173,893)
    report = {"failures": [], "seeds": seeds}
    for label,viewer in (("before",before),("after",after)):
        lab = Lab(viewer,output/label,(160,90),scenes=scenes)
        result = report[label] = dict(viewer=digest(viewer))
        for scene in ("mesh-thin","mesh-partial","mesh-clear"):
            trials = []
            for seed in seeds:
                frames = lab.run(scene,f"{scene}-{seed}",sequence=[dict(camera=camera((0,0,6)))]*32,
                                 rt_seed=seed,rt_samples=4,rt_frames=1,rt_bounces=3,rt_motion=0,
                                 rt_view="IndirectDiffuse",cycles_lights=1)
                require(len(frames)==32 and all(m["channel"]=="IndirectDiffuse" and
                        m["rt_seed"]==seed and m["rays_per_lobe"]==4 and m["max_bounces"]==3
                        and not m["denoised"] for _,m in frames),"incorrect signal or budget")
                trials.append(np.asarray([im[41:49,76:84] for im,_ in frames],dtype=float))
            rgb = np.array(trials)
            require(np.isfinite(rgb).all() and rgb.min()>=0,"invalid signal")
            result[scene] = dict(mean=float(rgb.mean()), variance=float(rgb.var(axis=1).mean()),
                                 seeds=rgb.mean(axis=(1,2,3,4)).tolist())
        save(output/"comparison.json",report)
    for scene in ("mesh-thin","mesh-partial","mesh-clear"):
        a,b = report["before"][scene],report["after"][scene]
        if scene=="mesh-clear":
            if a != b:
                report["failures"].append(scene+" control")
        elif not (a["mean"]>0 and abs(b["mean"]/a["mean"]-1)<=.10 and
                  b["variance"] < a["variance"]):
            report["failures"].append(scene)
    save(output/"comparison.json",report)
    require(not report["failures"],str(report["failures"]))


if __name__=="__main__":
    parser=ArgumentParser(description=__doc__)
    for name in ("scenes","before","after","output"):
        parser.add_argument(name,type=Path)
    parser.add_argument("--extended", action="store_true")
    run(**vars(parser.parse_args()))
