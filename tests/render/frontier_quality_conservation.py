"""Audit the static resolve against the matching unfiltered lighting series."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import save
from frontier_lab import Lab, require
from frontier_quality_compare import load, digest
from frontier_wavefront import lines


def run(viewer, scenes, output):
    lab = Lab(viewer,output,(160,90),scenes=scenes)
    report = {"viewer":digest(viewer),"cases":{},"failures":[]}
    for name in ("diffuse","smooth","glint","rough"):
        scene = load(scenes/(name+".gltf"))
        require(not any(any(m.get("emissiveFactor",[])) for m in scene["materials"]),
                "emission follows its own coverage integral")
        pose = scene["nodes"][0]["matrix"]
        for vb in (0,1):
            key = f"{name}-{vb}"
            jitter = None
            energies = []
            for channel in ("RawMean","Beauty"):
                label = key+"-"+channel
                frames = lab.run(name,label,sequence=[dict(camera=pose)]*32,tvb2=vb,
                                 rt_view=channel,rt_samples=4,rt_motion=0,rt_frames=1,
                                 rt_bounces=3,cycles_lights=1)
                require(len(frames)==32 and all(m["tvb2_active"]==bool(vb) and
                        m["channel"]==channel and m["denoised"]==(channel=="Beauty")
                        for _,m in frames),"unexpected route")
                offsets = [r["jitter"] for r in lines((output/label/"render.log").read_text(),
                                                       "FrontierRT","jitter")]
                jitter = jitter or offsets
                require(len(offsets)==32 and offsets==jitter and len(set(offsets))>=16,
                        "coverage mismatch")
                energies.append(np.array([(im@[.2126,.7152,.0722]).mean() for im,_ in frames]))
            raw,beauty = energies
            require(np.all(raw>0) and np.isfinite(beauty).all(),"invalid luminance")
            # Linear smoothing commutes with averaging the whole image.
            expected = beauty[6]
            residuals = []
            for n in range(8,33):
                expected += (raw[n-1]-expected)/min(n-5,12)
                residuals.append(float(beauty[n-1]/expected-1))
            report["cases"][key] = dict(residuals=residuals,raw=raw.tolist(),beauty=beauty.tolist())
            if max(map(abs,residuals))>.002:
                report["failures"].append(key)
            save(output/"conservation.json",report)
    require(not report["failures"],str(report["failures"]))


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    for key in ("viewer","scenes","output"):
        parser.add_argument(key,type=Path)
    run(**vars(parser.parse_args()))
