"""Prepare isolated cross-validation inputs without writing renderer caches to resources."""
import argparse
import json
import math
from pathlib import Path
import shutil
from urllib.parse import unquote

import numpy as np

from frontier_quality_suite import capture, digest, require, rotation, save

SOURCES = dict(cornell="CornellBox/CornellBox.gltf",sponza="GLTF_Sponza/sponza.gltf",
               sanmiguel="GLTF_SanMiguel/san_miguel.gltf")


def prepare(source, folder, name):
    folder.mkdir(parents=True,exist_ok=False)
    doc = json.loads(source.read_text())
    if name=="sanmiguel":
        # This source has neither cameras nor lights. Both renderers consume
        # the same physical fixture, with a directional source above the court.
        require(not doc.get("cameras") and "KHR_lights_punctual" not in doc.get("extensions",{}),
                "source now includes lighting or a camera")
        doc["cameras"]=[dict(type="perspective",perspective=dict(
            yfov=math.radians(55),aspectRatio=16/9,znear=.05,zfar=500))]
        eye = (10.,2.,5.)
        key = "KHR_lights_punctual"
        doc.setdefault("extensionsUsed",[]).append(key)
        doc.setdefault("extensions",{})[key] = dict(lights=[
            dict(name="Sun",type="directional",color=[1,1,1],intensity=6830)])
        for obj in [dict(camera=0,translation=eye,rotation=rotation(eye,(21.,3.,4.))),
                    dict(extensions={key:dict(light=0)},rotation=rotation((0,0,0),(.3,-1,.25)))]:
            doc["scenes"][doc.get("scene",0)]["nodes"].append(len(doc["nodes"]))
            doc["nodes"].append(obj)
    path = folder/(name+".gltf")
    assets = {}
    for item in doc.get("images",[])+doc["buffers"]:
        uri = item.get("uri","")
        if not uri or uri.startswith("data:"):
            continue
        src = (source.parent/unquote(uri)).resolve()
        dst = (folder/unquote(uri)).resolve()
        require(src.is_relative_to(source.parent.resolve()) and dst.is_relative_to(folder.resolve()),"unsafe URI")
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src,dst)
        assets[str(dst.relative_to(folder.resolve()))] = digest(src)
    save(path,doc)
    assets[path.name] = digest(path)
    save(folder/"inputs.json",assets)
    save(folder/"source.json",dict(path=str(source),sha256=digest(source)))


def evaluate(root, captures, name, modes=("hybrid",)):
    from frontier_quality_compare import references, display, capture as verified

    scene = root/"scenes"/name/(name+".gltf")
    (a,b), sources = references(root/"references"/name,scene)
    ref = .5*(a+b)
    def score(x, y):
        delta = abs(display(x)-display(y))
        lum = np.array([.2126,.7152,.0722])
        require(x.shape==y.shape and np.mean(y@lum)>0, "invalid image")
        return dict(mae=float(delta.mean()),p95=float(np.percentile(delta,95)),
                    bias=float((x@lum).mean()/(y@lum).mean()-1))
    report = dict(noise=score(a,b),sources=sources)
    builds = set()
    for mode in modes:
        image, binary = verified(captures/name,mode,scene)
        builds.add(binary)
        report[mode] = score(image,ref)
    require(len(builds)==1,"mixed builds")
    report["viewer"] = builds.pop()
    save(captures/name/"comparison.json",report)
    require(report["noise"]["mae"]<.025 and report["noise"]["p95"]<.08
            and abs(report["noise"]["bias"])<=.01,"inconclusive reference")
    require(all(abs(report[m]["bias"])<=.05 for m in modes),"brightness mismatch")


if __name__=="__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("root",type=Path)
    cli.add_argument("--scenes",choices=SOURCES,nargs="+",default=list(SOURCES))
    cli.add_argument("--viewer",type=Path)
    cli.add_argument("--output",type=Path)
    cli.add_argument("--compare",type=Path)
    cli.add_argument("--include-pt", action="store_true", help="Replay the original dual-renderer protocol")
    args = cli.parse_args()
    modes = ("hybrid", "pt") if args.include_pt else ("hybrid",)
    failures = []
    for name in args.scenes:
        folder = args.root/name
        if args.compare:
            try:
                evaluate(args.root, args.compare, name, modes)
            except ValueError as error:
                failures.append((name, str(error)))
        elif args.viewer:
            capture(args.viewer,folder,args.output,[name],modes)
        else:
            prepare(Path("resources/scene")/SOURCES[name],folder,name)
    require(not failures, str(failures))
