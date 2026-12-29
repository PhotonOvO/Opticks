"""Verify direct shadow classification with the same sample streams and lights."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import save
from frontier_lab import Lab, require, compare_views
from frontier_quality_compare import ROI


def run(root, viewer, output, scene, vb):
    output.mkdir(parents=True, exist_ok=False)
    fixture = scene.startswith("sun-")
    inputs = root/("H08/long/scenes" if fixture else "Q03/scene")
    lab = Lab(viewer,output,(160,90) if fixture else (960,540),scenes=inputs)
    data, images = {}, {}
    reference = None
    for channel in ("TransmittedDirect","OpaqueDirect","Direct"):
        args = {"frontier_aov":channel} if channel=="Direct" else {"rt_view":channel}
        image, info = lab.run(scene,channel,tvb2=vb,rt_samples=4,rt_frames=32,
                              rt_motion=0,rt_bounces=3,cycles_lights=1,**args)
        if reference is None:
            reference = info
        compare_views(info, reference)
        require(info["channel"]==channel and info["tvb2_active"]==bool(vb) and
                not info["denoised"] and image.min()>=0, "wrong channel")
        images[channel] = image.astype(float)
        y = image@[.2126,.7152,.0722]
        data[channel] = dict(full=float(y.mean()))
        for k,(x,t,r,b) in ROI.get(scene,{"center":(76,41,84,49)}).items():
            data[channel][k] = float(y[t:b,x:r].mean())
        save(output/"shadow.json",data)
    direct = images["Direct"]
    err = abs(images["TransmittedDirect"]+images["OpaqueDirect"]-direct)
    data["relative_l1"]=float(err.sum()/max(1.e-10,direct.sum()))
    save(output/"shadow.json",data)
    require(data["relative_l1"]<.002 and direct.max()>0, "direct decomposition")
    if fixture:
        blocked = scene=="sun-opaque"
        transmitted = scene in ("sun-thin","sun-volume","sun-partial")
        full = data["Direct"]["center"]
        require((full==0) == blocked, "occlusion")
        require((data["TransmittedDirect"]["center"]>0) == transmitted, "lost crossing")
        require((data["OpaqueDirect"]["center"]>0) == (not blocked and not transmitted),
                "unexpected clear connection")


if __name__=="__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("root","viewer","output"):
        parser.add_argument(key,type=Path)
    parser.add_argument("scene")
    parser.add_argument("--vb",type=int,choices=(0,1),default=1)
    run(**vars(parser.parse_args()))
