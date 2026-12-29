"""Distinguish an absent glTF material slot from an explicit empty material."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, save
from frontier_lab import Lab, require
from frontier_quality_panels import LIGHT
from frontier_quality_suite import read, digest
from frontier_quality_compare import load

ANGLES = dict(normal=0.,oblique=.8,grazing=1.3)


def fixtures(folder, control=False):
    folder.mkdir(parents=True,exist_ok=False)
    for name,angle in ANGLES.items():
        scene=Scene(folder,name)
        scene.doc["cameras"][0]["perspective"]["aspectRatio"]=16/9
        scene.doc.update(extensionsUsed=[LIGHT],extensions={LIGHT:dict(lights=[
            dict(type="directional",intensity=683,color=[1]*3)])})
        scene.node(rotation=[0,np.sin(angle/2),0,np.cos(angle/2)],extensions={LIGHT:dict(light=0)})
        scene.doc["materials"]=[{}]
        if control:
            # Blender 5.2 default Principled BSDF. This is a separate
            # diagnostic, never substituted for the materialless reference.
            left = scene.material((.8,)*3,.5,0.)
            scene.add(left,(-3,0,-.05),(6,8,.1))
        else:
            scene.add(None,(-3,0,-.05),(6,8,.1))
            scene.doc["meshes"][-1]["primitives"][0].pop("material")
        scene.add(0,(3,0,-.05),(6,8,.1))
        scene.finish("Left default Principled" if control else "Left unassigned, right empty material")


def run(root,viewer,output):
    folder=root/"scenes"
    lab=Lab(viewer,output,(160,90),scenes=folder)
    report={}
    failures=[]
    for name,angle in ANGLES.items():
        doc=load(folder/(name+".gltf"))
        require([p.get("material") for mesh in doc["meshes"] for p in mesh["primitives"]]
                ==[None,0] and doc["materials"]==[{}],"missing material distinction")
        refs=[]
        for seed in (4111,12345):
            path=root/name/f"cycles-{seed}.exr"
            info=load(path.with_suffix(".json"))
            require(info["sha256"]==digest(folder/(name+".gltf")) and info["seed"]==seed
                    and info["exr_sha256"]==digest(path) and info["samples"]>=1024
                    and not info["denoised"],"reference changed")
            reference=read(path)
            control=root.parent/"control"/name/path.name
            control_meta=load(control.with_suffix(".json"))
            require(control_meta["seed"]==seed and control_meta["samples"]==info["samples"]
                    and control_meta["sha256"]==digest(root.parent/"control/scenes"/(name+".gltf"))
                    and control_meta["exr_sha256"]==digest(control) and not control_meta["denoised"]
                    and np.array_equal(reference,read(control)), "unverified default BSDF")
            refs.append(reference)
        for vb in (0,1):
            image,meta=lab.run(name,f"{name}-{vb}",tvb2=vb,rt_view="RawMean",rt_frames=32,
                               rt_samples=4,rt_motion=0,rt_bounces=3,cycles_lights=1)
            require(meta["tvb2_active"]==bool(vb) and not meta["denoised"],"unexpected path")
            for label,x in (("unassigned",60),("explicit",100)):
                key=f"{name}-{vb}-{label}"
                a,b,y=[float(im[36:54,x-8:x+8].mean()) for im in (*refs,image)]
                ref=.5*(a+b)
                require(ref>0 and abs(a-b)<.02*ref,"reference noise")
                report[key]=dict(reference=ref,observed=y,bias=y/ref-1,
                                 lambert_equivalent=ref*np.pi/float(np.cos(angle)))
                if abs(y/ref-1)>.10:
                    failures.append(key)
                save(output/"unassigned.json",report)
    require(not failures,str(failures))


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root",type=Path)
    parser.add_argument("--test",type=Path,nargs=2)
    parser.add_argument("--control",action="store_true")
    args=parser.parse_args()
    if args.test:
        run(args.root,*args.test)
    else:
        fixtures(args.root/"scenes",args.control)
