"""Secondary-light probability test using a mirror and a diffuse receiver."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, camera, save
from frontier_lab import Lab, require
from frontier_quality_panels import LIGHT
from frontier_quality_suite import digest

CASES = {"single":[1], "equal":[1]*8, "pair":[1,31], "reverse":[31,1],
         "odd":[1,2,16,17,9], "tail":[1,1,1,1,16]}


def fixtures(folder):
    folder.mkdir(parents=True,exist_ok=False)
    for name, weights in CASES.items():
        scene = Scene(folder,name)
        scene.doc["cameras"][0]["perspective"]["aspectRatio"] = 16/9
        lights = [dict(type="point",color=[1]*3,intensity=683*16*w/sum(weights)) for w in weights]
        scene.doc.update(extensionsUsed=[LIGHT],extensions={LIGHT:dict(lights=lights)})
        for i in range(len(weights)):
            scene.node(translation=[0,0,4],extensions={LIGHT:dict(light=i)})
        scene.add(scene.material((1.,)*3,0.,1.), (0,0,-.05),(40,40,.1))
        scene.add(scene.material((.5,)*3,1.), (0,0,8.05),(40,40,.1))
        scene.finish("Constant power split among coincident lights illuminating the reflected wall")


def run(before,after,output):
    folder = output/"scenes"
    fixtures(folder)
    report = {}
    for label,viewer in (("before",before),("after",after)):
        lab = Lab(viewer,output/label,size=(160,90),scenes=folder)
        result = report[label] = dict(viewer=digest(viewer))
        for name in CASES:
            frames = lab.run(name,name,sequence=[dict(camera=camera((0,0,6)))]*32,
                             rt_frames=1,rt_motion=0,rt_view="IndirectSpecular",rt_samples=4,
                             rt_bounces=1,cycles_lights=1)
            require(len(frames)==32 and all(m["channel"]=="IndirectSpecular" and
                    m["rays_per_lobe"]==4 and m["max_bounces"]==1 and not m["denoised"]
                    for _,m in frames),"invalid configuration")
            values = np.array([im[24:66,48:112] for im,_ in frames],dtype=float)
            if name=="single":
                require(np.min(values)>0,"missing reference reflection")
                target = values
            error = values/target-1
            result[name] = dict(bias=float(error.mean()),variance=float(error.var()),
                                mean_mse=float(np.square(error.mean(axis=0)).mean()))
            save(output/"secondary.json",report)
    for name in CASES:
        a,b = [report[label][name] for label in ("before","after")]
        require(abs(b["bias"])<.02,"energy "+name)
        if name in ("pair","reverse","odd"):
            require(b["variance"]<a["variance"] and b["mean_mse"]<a["mean_mse"],"variance "+name)
        else:
            require(b["mean_mse"]<=a["mean_mse"]+1.e-8,"unpaired light changed "+name)


if __name__=="__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("before","after","output"):
        parser.add_argument(key,type=Path)
    run(**vars(parser.parse_args()))
