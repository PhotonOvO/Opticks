"""Compare the same planar surfaces and analytic illumination in Cycles and Opticks."""
import argparse
import math
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, camera, save
from frontier_lab import Lab, require
from frontier_quality_suite import read, digest
from frontier_quality_compare import load

SG = "KHR_materials_pbrSpecularGlossiness"
LIGHT = "KHR_lights_punctual"
CASES = {
    "diffuse": (0, 35, .004, .6),
    "grazing": (75, 35, .004, .6),
    "glint": (75, -75, .004, .6),
    "dielectric": (75, -75, None, .6),
    "smooth": (40, -40, .04, .3),
    "rough": (40, -40, .04, .85),
}


LOCAL = {
    "point": ("point", 0., .25),
    "spot": ("spot", 0., .25),
    "metal": ("point", 1., .65),
    "black": ("spot", 0., 0.),
}


def local_lights(root):
    root.mkdir(parents=True,exist_ok=False)
    for name,(kind,metal,color) in LOCAL.items():
        f = Scene(root,name)
        f.doc["cameras"][0]["perspective"]["aspectRatio"] = 16/9
        lamp = dict(type=kind,intensity=683*16,color=[1,1,1])
        if kind=="spot":
            lamp.update(spot=dict(innerConeAngle=.4,outerConeAngle=.6))
        f.doc.update(extensionsUsed=[LIGHT],extensions={LIGHT:dict(lights=[lamp])})
        f.node(name="local",translation=[0,0,4],extensions={LIGHT:dict(light=0)})
        f.add(f.material((color,)*3,.5,metal),(0,0,-.05),(32,32,.1))
        f.finish("Local source, unit incident radiance on the central normal")


def make(root):
    root.mkdir(parents=True,exist_ok=False)
    for name,(view,sun,tint,rough) in CASES.items():
        f = Scene(root,name)
        v, a = map(math.radians,(view,sun))
        f.doc["cameras"][0]["perspective"]["aspectRatio"] = 16/9
        f.doc["nodes"][0]["matrix"] = camera((6*math.sin(v),0,6*math.cos(v)))
        f.doc.update(extensionsUsed=[LIGHT],extensions={LIGHT:dict(lights=[
            dict(type="directional", intensity=683, color=[1,1,1])])})
        f.node(name="sun",rotation=[0,math.sin(a/2),0,math.cos(a/2)],extensions={LIGHT:dict(light=0)})
        ext = {} if tint is None else {SG:dict(diffuseFactor=[.25,.25,.25,1],
                                               specularFactor=[tint]*3,glossinessFactor=1-rough)}
        m = f.material((.25,)*3,rough,extensions=ext)
        f.add(m,(0,0,-.05),(32,32,.1))
        f.finish("Planar BRDF, center patch has no indirect illumination")


def run(root, viewer, out, mode, local):
    out.mkdir(parents=True,exist_ok=False)
    lab = Lab(viewer,out,size=(160,90),scenes=root/"scenes")
    results = {}
    for name in (LOCAL if local else CASES):
        inputs = []
        for seed in (4111,12345):
            path = root/name/f"cycles-{seed}.exr"
            data = load(path.with_suffix(".json"))
            require(data["seed"]==seed and data["samples"]>=1024 and not data["denoised"]
                    and data["background"]==[0,0,0,1] and data["strength"]==1
                    and data["exr_sha256"]==digest(path)
                    and data["sha256"]==digest(root/"scenes"/(name+".gltf")), "invalid reference")
            inputs.append(read(path))
        opts = dict(pt_samples=256,pt_bounces=4) if mode=="PathTracing" else dict(rt_frames=32,rt_samples=4)
        image,meta = lab.run(name,name,mode=mode,cycles_lights=1,**opts)
        require(meta["environment_intensity"]==0 and meta["exposure"]==1,"lighting")
        x,a,b = [float(im[41:49,76:84].mean()) for im in [image,*inputs]]
        require(min(a,b)>0 and abs(a/b-1)<.02,"noisy reference")
        bias = x/((a+b)/2)-1
        results[name] = dict(test=x,cycles=[a,b],bias=bias)
        print(name,round(bias,5),flush=True)
        save(out/"panels.json",results)
    require(all(abs(v["bias"])<=(.10 if k in ("diffuse","grazing","point","spot") else .15)
                for k,v in results.items()),"panel bias")


if __name__=="__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("root",type=Path)
    cli.add_argument("--viewer",type=Path)
    cli.add_argument("--output",type=Path)
    cli.add_argument("--mode",choices=("PathTracing","HybridRT"),default="HybridRT")
    cli.add_argument("--local",action="store_true")
    args = cli.parse_args()
    if args.viewer:
        run(args.root,args.viewer,args.output,args.mode,args.local)
    else:
        (local_lights if args.local else make)(args.root/"scenes")
