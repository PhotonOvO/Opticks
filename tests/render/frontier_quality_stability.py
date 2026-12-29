"""Track display error, highlight bias and flicker over a static MetalFX sequence."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import save
from frontier_lab import Lab, require
from frontier_quality_suite import read
from frontier_compare import display
from frontier_quality_compare import load


def measure(viewer, fixture, output, name):
    lab = Lab(viewer,output,(160,90),scenes=fixture/"scenes")
    pose = load(fixture/"scenes"/(name+".gltf"))["nodes"][0]["matrix"]
    frames = lab.run(name,"static",sequence=[dict(camera=pose) for _ in range(32)],
                     cycles_lights=1,rt_samples=4,rt_frames=1,rt_motion=0)
    require(all(m["denoiser"]=="MTL4FXTemporalDenoisedScaler" and
                m["render_width"]==160 and m["render_height"]==90 for _,m in frames),"wrong path")
    target = np.mean([read(fixture/name/f"cycles-{s}.exr") for s in (4111,12345)],axis=0)
    images = np.stack([x for x,_ in frames[8:]])
    error = abs(display(images)-display(target))
    step = abs(np.diff(display(images),axis=0))
    bias = images[:,41:49,76:84].mean(axis=(1,2,3))/target[41:49,76:84].mean()-1
    result = dict(mae=float(error.mean()), p95=float(np.percentile(error,95)),
                  flicker=float(step.mean()), flicker95=float(np.percentile(step,95)),
                  bias=bias.tolist(),bias95=float(np.percentile(abs(bias),95)))
    save(output/"temporal.json",result)
    return result


if __name__=="__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    for arg in ("original","candidate","fixture","output"):
        cli.add_argument(arg,type=Path)
    cli.add_argument("--name",default="smooth")
    args = cli.parse_args()
    args.output.mkdir(parents=True,exist_ok=False)
    a,b = [measure(viewer,args.fixture,args.output/k,args.name)
           for k,viewer in [("before",args.original),("after",args.candidate)]]
    require(b["bias95"]<=.15 and b["mae"]<a["mae"] and b["p95"]<a["p95"],"quality regression")
    require(b["flicker95"]<=a["flicker95"] and b["flicker"]<=a["flicker"],"temporal regression")
