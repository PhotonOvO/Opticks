"""Measure off-axis refraction through paired untextured glass faces."""
from argparse import ArgumentParser
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, camera, save
from frontier_lab import Lab, require


def run(viewer, output):
    folder = output/"scenes"
    folder.mkdir(parents=True, exist_ok=False)
    lab = Lab(viewer, output, (160,90), scenes=folder)
    report = {}
    failures = []
    for slope in (-.8,.8):
        theta = np.arctan(slope)
        ior = 1.5
        refracted = np.arcsin(np.sin(theta)/ior)
        ci, ct = np.cos(theta), np.cos(refracted)
        f = .5*(((ci-ior*ct)/(ci+ior*ct))**2+((ior*ci-ct)/(ior*ci+ct))**2)
        for width in (.6,1.2):
            name = f"pane-{slope}-{width}"
            plane = Scene(folder,name)
            plane.doc["cameras"][0]["perspective"]["aspectRatio"] = 16/9
            pose = camera((-6*slope,0,6))
            plane.doc["nodes"][0]["matrix"] = pose
            glass = plane.material((1.,)*3,0.,doubleSided=True,extensions={
                "KHR_materials_transmission":dict(transmissionFactor=1.),
                "KHR_materials_ior":dict(ior=ior)})
            plane.add(glass,(0,0,2),(16,16,width))
            # Snell's law predicts a parallel exit with a lateral offset.
            offset = width*(np.tan(refracted)-slope)
            emitter = plane.material((0.,)*3,emit=(1.,)*3)
            plane.add(emitter,(offset,0,-.005),(.32,1,.01))
            plane.finish("Unit source centered on the refracted chief ray")
            for vb in (0,1):
                key = f"{name}-{vb}"
                frames = lab.run(name,key,rt_view="IndirectDiffuse",tvb2=vb,rt_frames=1,
                                 rt_samples=4,rt_motion=0,rt_bounces=3,cycles_lights=1,
                                 sequence=[dict(camera=pose)]*32)
                require(len(frames)==32 and all(m["channel"]=="IndirectDiffuse" and
                        m["tvb2_active"]==bool(vb) and not m["denoised"] for _,m in frames),
                        "wrong signal")
                energy = float(np.mean([im[43:47,79:81].mean() for im,_ in frames]))
                target = float((1-f)**2)
                report[key] = dict(expected=target,observed=energy,offset=float(offset))
                save(output/"pane.json",report)
                if abs(energy/target-1)>.10:
                    failures.append(key)
    require(not failures,str(failures))


if __name__=="__main__":
    parser=ArgumentParser(description=__doc__)
    parser.add_argument("viewer",type=Path)
    parser.add_argument("output",type=Path)
    run(**vars(parser.parse_args()))
