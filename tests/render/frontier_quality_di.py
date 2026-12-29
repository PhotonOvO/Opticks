"""ReSTIR DI energy and variance with known sums of differently weighted lights."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, camera, save
from frontier_lab import Lab, require
from frontier_quality_panels import LIGHT


def generate(folder, name, weights):
    f = Scene(folder, name)
    f.doc["cameras"][0]["perspective"]["aspectRatio"] = 16/9
    lights = [dict(type="point",color=[1]*3,intensity=683*16*float(w)/sum(weights))
              for w in weights]
    f.doc.update(extensionsUsed=[LIGHT],extensions={LIGHT:dict(lights=lights)})
    for i in range(len(lights)):
        f.node(name=f"lamp_{i}",translation=[0,0,4],extensions={LIGHT:dict(light=i)})
    f.add(f.material((.25,)*3,.5),(0,0,-.05),(32,32,.1))
    f.finish("Equal total radiant intensity, coincident isotropic emitters")


def measure(viewer, folder):
    scenes = folder/"scenes"
    scenes.mkdir(parents=True,exist_ok=False)
    cases = {"single":[1.], "sparse":[.01]*63+[1.],
             "odd":[.01]*22+[1.]+[.01]*14, "uniform":[1.]*64}
    for name, weights in cases.items():
        generate(scenes,name,weights)
    lab = Lab(viewer,folder,size=(160,90),scenes=scenes)
    report = {}
    for name in cases:
        frames = lab.run(name,name,sequence=[dict(camera=camera((0,0,6)))]*32,
                         rt_frames=1,rt_samples=4,rt_motion=0,rt_bounces=3,
                         rt_view="DirectDiffuse",cycles_lights=1)
        require(all(m["restir"] and not m["rt_light_tree"] and m["rays_per_lobe"]==4
                    and m["channel"]=="DirectDiffuse" for _,m in frames),"wrong route")
        values = np.stack([im[16:74,24:136].mean(axis=2) for im,_ in frames]).astype(float)
        if name=="single":
            target = values
            require(np.min(target)>0, "unlit control")
        errors = values/target-1
        report[name] = dict(bias=float(errors.mean()), rms=float(np.mean(errors**2)**.5),
                            mean_rms=float(np.mean(errors.mean(axis=0)**2)**.5))
        save(folder/"di.json",report)
    return report


def run(before, after, output):
    a, b = [measure(viewer,output/name) for name,viewer in (("before",before),("after",after))]
    for k,v in b.items():
        require(abs(v["bias"])<.02, "DI energy "+k)
        if k in ("odd","sparse"):
            require(v["rms"]<=a[k]["rms"] and v["mean_rms"]<a[k]["mean_rms"], "DI variance "+k)
        else:
            require(v["rms"]<.002, "uniform lights "+k)


if __name__=="__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    for key in ("before","after","output"):
        cli.add_argument(key,type=Path)
    run(**vars(cli.parse_args()))
