"""A point source off the specular direction has no support on a perfect mirror."""
from argparse import ArgumentParser
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, camera, save
from frontier_lab import Lab, require
from frontier_quality_panels import LIGHT


def run(viewer, output):
    scenes = output/"scenes"
    scenes.mkdir(parents=True,exist_ok=False)
    lab = Lab(viewer, output, (161,91), scenes=scenes)
    report = {}
    failures = []
    for rough in (0., .18):
        name = f"boundary-{rough}"
        f = Scene(scenes,name)
        f.doc["cameras"][0]["perspective"]["aspectRatio"] = 161/91
        f.doc.update(extensionsUsed=[LIGHT],extensions={
            LIGHT:dict(lights=[dict(type="point", intensity=683*16., color=[1]*3)])})
        f.node(name="point",translation=[.08,0,4],extensions={LIGHT:dict(light=0)})
        material = f.material((1.,)*3,rough,doubleSided=True,
                              extensions={"KHR_materials_transmission":dict(transmissionFactor=.9)})
        f.add(material,(0,0,-.05),(16,16,.1))
        f.finish("Off-axis point-source reflection, no environment")
        for vb in (0,1):
            key = f"{name}-{vb}"
            images = lab.run(name,key,rt_view="DirectSpecular",rt_motion=0,rt_samples=4,
                             rt_frames=1,rt_bounces=3,tvb2=vb,cycles_lights=1,
                             sequence=[dict(camera=camera((0,0,6)))]*8)
            require(len(images)==8 and all(info["channel"]=="DirectSpecular"
                    and not info["denoised"] and info["tvb2_active"]==bool(vb)
                    for _,info in images), "unexpected path")
            nl = 1/np.hypot(1,.02)
            nh2 = .5*(1+nl)
            a2 = rough**4
            density = a2/(np.pi*((1-nh2)+a2*nh2)**2)
            smith = 2*nl/(nl+np.sqrt(nl**2+a2*(1-nl**2)))
            fresnel = .04+.96*(1-np.sqrt(nh2))**5
            expected = float(density*fresnel*smith*.25*nl**2)
            samples = np.array([image[45,80].mean() for image,_ in images])
            report[key] = dict(expected=expected,min=float(samples.min()),max=float(samples.max()))
            if not np.allclose(samples,expected,rtol=.10,atol=1.e-6):
                failures.append(key)
            save(output/"delta.json",report)
    require(not failures,str(failures))


if __name__=="__main__":
    cli = ArgumentParser(description=__doc__)
    cli.add_argument("viewer",type=Path)
    cli.add_argument("output",type=Path)
    run(**vars(cli.parse_args()))
