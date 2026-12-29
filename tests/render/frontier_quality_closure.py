"""Validate same-dispatch lobe closure and coverage over complete streams."""
from argparse import ArgumentParser
from pathlib import Path

import numpy as np

from frontier_fixtures import save
from frontier_lab import Lab, require
from frontier_quality_suite import VIEWS, digest
from frontier_wavefront import lines


def audit(log, frames, pixels):
    rows = lines(log, "FrontierClosure")
    require(len(rows)==frames and [int(r["frame"]) for r in rows]==list(range(frames)),
            "missing or duplicate frame")
    for row in rows:
        require(int(row["hits"])+int(row["misses"])==pixels and int(row["hits"])>0,
                "invalid coverage")
        counts = list(map(int,row["terms"].split(",")))
        require(len(counts)==5 and all(0<=n<=int(row["hits"]) for n in counts),
                "invalid components")
        error = float(row["maximum"])
        require(int(row["invalid"])==0 and 0<=error<=.002, "same-frame energy mismatch")
    return dict(maximum=max(float(r["maximum"]) for r in rows),
                nonzero=np.sum([list(map(int,r["terms"].split(","))) for r in rows],axis=0).tolist())


def run(root, viewer, output, views):
    output.mkdir(parents=True,exist_ok=False)
    lab = Lab(viewer,output,(960,540),scenes=root/"Q03/scene")
    report = dict(viewer=digest(viewer), captures={}, failures=[])
    for name in views:
        for vb in (0,1):
            key = f"{name}-{vb}"
            image, meta = lab.run(name,key,rt_view="Noisy",tvb2=vb,rt_motion=0,
                                  rt_frames=32,rt_bounces=3,rt_samples=4,cycles_lights=1)
            require(meta["tvb2_active"]==bool(vb) and not meta["denoised"] and
                    meta["channel"]=="Noisy" and np.isfinite(image).all() and image.min()>=0,
                    "wrong signal")
            try:
                result = audit((output/key/"render.log").read_text(),32,960*540)
                report["captures"][key] = result
            except ValueError as error:
                report["failures"].append([key,str(error)])
            save(output/"closure.json",report)
    require(not report["failures"],str(report["failures"]))
    require(all(np.sum([r["nonzero"] for r in report["captures"].values()],axis=0)>0),
            "unexercised lobe")


if __name__=="__main__":
    cli = ArgumentParser(description=__doc__)
    for key in ("root","viewer","output"):
        cli.add_argument(key,type=Path)
    cli.add_argument("--views",nargs="+",choices=VIEWS,default=list(VIEWS))
    run(**vars(cli.parse_args()))
