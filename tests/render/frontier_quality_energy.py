"""Measure primary AOV closure at fixed sample count and registered linear luminance."""
import argparse
from pathlib import Path

import numpy as np

from frontier_lab import Lab, require, compare_views
from frontier_fixtures import save
from frontier_quality_compare import ROI, references
from frontier_quality_suite import VIEWS

SIGNALS = ("DirectDiffuse", "DirectSpecular", "IndirectDiffuse", "IndirectSpecular", "Emission")


def closure(components, raw):
    require(all(a.shape==raw.shape and np.isfinite(a).all() and a.min()>=0 for a in components)
            and len(components)==len(SIGNALS), "bad AOV")
    diff = abs(sum(a.astype(float) for a in components)-raw)
    # Each AOV and the composite are rounded to binary16 independently.
    error = float((diff/np.maximum(abs(raw),1e-4)).max())
    require(error<=.002, f"energy mismatch {error}")
    return error


def run(root, viewer, view, output, vb):
    output.mkdir(parents=True,exist_ok=False)
    folder = root/"Q03/scene"
    (a,b),_ = references(root/"Q04"/view,folder/(view+".gltf"))
    lab = Lab(viewer,output,size=(960,540),scenes=folder)
    signals = {"Cycles":.5*(a+b)}
    report = {}
    first = None
    for channel in (*SIGNALS,"Noisy","Beauty"):
        rgb,info = lab.run(view,channel,rt_view=channel,tvb2=vb,rt_samples=4,
                           rt_bounces=3,rt_frames=32,rt_motion=0,cycles_lights=1)
        if first is None:
            first=info
        compare_views(info,first)
        require(info["rt_frames"]==32 and info["rays_per_lobe"]==4
                and info["denoiser"]=="MTL4FXTemporalDenoisedScaler", "budget")
        signals[channel] = rgb
        for region,(l,t,r,d) in dict(full=(0,0,960,540),**ROI[view]).items():
            report[region] = {k:float(np.mean(x[t:d,l:r]@np.array([.2126,.7152,.0722])))
                              for k,x in signals.items()}
        save(output/"energy.json",report)
    report["max_error"] = closure([signals[k] for k in SIGNALS], signals["Noisy"])
    save(output/"energy.json",report)


if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    for arg in ("root","viewer","output"):
        cli.add_argument(arg,type=Path)
    cli.add_argument("--view",choices=VIEWS,default="west")
    cli.add_argument("--vb",type=int,choices=[0,1],default=1)
    run(**vars(cli.parse_args()))
