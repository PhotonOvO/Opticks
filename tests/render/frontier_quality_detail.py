"""Compare spatial detail against Cycles on the original frozen ROIs."""
from argparse import ArgumentParser
from pathlib import Path

import numpy as np

from frontier_compare import display
from frontier_fixtures import save
from frontier_lab import require
from frontier_quality_compare import capture, load, references, ROI
from frontier_quality_suite import digest


GROUPS = {
    "reflection": {"reflection","road_pools","glass","bottles"},
    "light": {"cafe","lit_window","bulb"},
    "shadow": {"road_shadow","shade","arcade"},
    "texture": {"road","road_sun","facade","awning","wall"},
}


def detail(test,reference):
    require(test.shape==reference.shape and test.ndim==3 and min(test.shape[:2])>1
            and np.isfinite(test).all() and np.isfinite(reference).all(),"invalid image")
    residual = test.astype(float)-reference
    errors = [np.diff(residual,axis=i) for i in (0,1)]
    count = sum(e.size for e in errors)
    return float(sum(abs(e).sum() for e in errors)/count),count


def run(root, candidate, output):
    report = dict(views={},groups={},failures=[])
    base = root/"Q05/base/metrics.json"
    require(digest(base)==base.with_suffix(".sha256").read_text().strip(),"changed baseline")
    frozen = load(base)
    builds = set()
    for name,regions in ROI.items():
        scene = root/"Q03/scene"/(name+".gltf")
        (a,b),sources = references(root/"Q04"/name,scene)
        require(frozen["views"][name]["sources"]==sources,"changed references")
        reference = .5*(a+b)
        before,binary = capture(root/"Q02/calibrated"/name,"hybrid",scene)
        require(binary==frozen["viewer"],"wrong baseline")
        after,viewer = capture(candidate/name,"hybrid",scene)
        builds.add(viewer)
        row = report["views"][name] = dict(regions={})
        y = np.array([.2126,.7152,.0722])
        highlights = (reference@y)>10
        if highlights.any():
            row["bright"] = dict(count=int(highlights.sum()))
            for label,img in (("before",before),("after",after)):
                row["bright"][label] = float((img[highlights]@y).sum()/(reference[highlights]@y).sum()-1)
        for region,(l,t,r,d) in regions.items():
            category, = [k for k,v in GROUPS.items() if region in v]
            entry = row["regions"][region] = dict(group=category)
            target = display(reference[t:d,l:r])
            for label,img in (("before",before),("after",after)):
                entry[label],entry["count"] = detail(display(img[t:d,l:r]),target)
    require(len(builds)==1,"mixed builds")
    report["viewer"] = builds.pop()
    for key in GROUPS:
        patches = [r for v in report["views"].values() for r in v["regions"].values()
                   if r["group"]==key]
        values = report["groups"][key] = {k:float(np.average([r[k] for r in patches],
                                            weights=[r["count"] for r in patches]))
                                       for k in ("before","after")}
        if values["after"]>=values["before"]:
            report["failures"].append(key)
    save(output,report)
    require(not report["failures"],str(report["failures"]))


if __name__=="__main__":
    cli=ArgumentParser(description=__doc__)
    for key in ("root","candidate","output"):
        cli.add_argument(key,type=Path)
    run(**vars(cli.parse_args()))
