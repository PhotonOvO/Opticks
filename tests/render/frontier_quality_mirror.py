"""Exercise small mesh lights in a visible mirror and behind an opaque blocker."""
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
    for kind, rough, metal in (("mirror",0.,1.), ("rough",.6,1.), ("matte",.8,0.)):
        for blocked in (False,True):
            name = kind+("-blocked" if blocked else "-open")
            scene = Scene(folder,name)
            scene.doc["cameras"][0]["perspective"]["aspectRatio"] = 16/9
            scene.doc["nodes"][0]["matrix"] = camera((-4,0,4))
            scene.add(scene.material((.8,)*3, rough, metal),(0,0,-.05),(20,20,.1))
            scene.add(scene.material((0.,)*3,emit=(1.,)*3),(4,0,4),(1.5,1.5,.05))
            if blocked:
                scene.add(scene.material((0.,)*3),(2,0,2),(2.,2.,.1))
            scene.finish("Isolate direct illumination from a small mesh emitter")
            for vb in (0,1):
                channel = "DirectSpecular" if metal else "DirectDiffuse"
                key = f"{name}-{vb}"
                image, info = lab.run(name,key,rt_view=channel,rt_motion=0,rt_samples=4,
                                      rt_frames=32,rt_bounces=3,tvb2=vb,cycles_lights=1)
                require(info["channel"]==channel and not info["denoised"]
                        and info["tvb2_active"]==bool(vb) and info["environment_intensity"]==0
                        and not info["preview_sun_active"], "wrong path or lighting")
                patch = image[43:47,78:82].astype(float)
                energy = float(patch.mean())
                report[key] = dict(mean=energy, maximum=float(patch.max()))
                if blocked:
                    ok = patch.max() <= 1.e-5
                elif kind == "mirror":
                    target = .8+.2*(1-1/np.sqrt(2))**5
                    ok = abs(energy/target-1) <= .15
                else:
                    ok = 0 < energy < .8
                if not ok:
                    failures.append(key)
                save(output/"mirror.json",report)
    require(not failures, str(failures))


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("output", type=Path)
    run(**vars(parser.parse_args()))
