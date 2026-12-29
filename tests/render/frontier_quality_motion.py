"""Verify static coverage, emitter motion, disocclusion, and camera cuts at 1:1."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, camera, save
from frontier_lab import Lab, require
from frontier_wavefront import lines


def run(viewer, output, vb, motion):
    output.mkdir(parents=True,exist_ok=False)
    lab = Lab(viewer,output,(320,180))
    f = Scene(lab.scenes,"moving-emitter")
    m = f.material((0,0,0),emit=(1.,.5,.25))
    node = f.add(m, (0,0,-.01), (.35,.35,.02))
    f.finish("A single moving emission source on black",node)
    frames = []
    # No illumination or other geometry can account for light at the old position.
    for i in range(56):
        x = 0 if i<16 else min(2.,(i-15)*.25) if i<32 else 0
        cam = 2. if 32<=i<44 else 0.
        frames.append(dict(camera=camera((cam,0,6),(cam,0,0)),cut=i in (32,44),
                           translations=[dict(node=node,xyz=[x,0,-.01])]))
    results = lab.run("moving-emitter","coverage",sequence=frames,tvb2=vb,cycles_lights=1,
                      rt_frames=1,rt_motion=motion,rt_samples=4,rt_bounces=3)
    rows = []
    focal = 90/np.tan(np.pi/8)
    for i,(image,meta) in enumerate(results):
        require(meta["rt_motion"]==bool(motion) and meta["camera_cut_serial"]==int(i>=32)+int(i>=44) and
                meta["denoiser"]=="MTL4FXTemporalDenoisedScaler" and
                meta["render_width"]==320 and meta["render_height"]==180,"wrong sequence")
        x = frames[i]["translations"][0]["xyz"][0]-frames[i]["camera"][12]
        center = 160+focal*x/6
        y = image[:,:,0]
        mass = float(y.sum())
        require(mass>0,"lost emitter")
        col = np.arange(320)+.5
        centroid = float((y.sum(axis=0)@col)/mass)
        ghost = float(y[:,abs(col-center)>9].sum()/mass)
        rows.append(dict(centroid_error=centroid-center, ghost=ghost,
                         bias=mass/(.35*focal/6)**2-1))
    save(output/"motion.json",rows)
    log=(output/"coverage/render.log").read_text()
    jitters = {x["jitter"] for x in lines(log,"FrontierRT","jitter")}
    require(len(jitters)>=16,"no subpixel sequence")
    require(max(abs(x["centroid_error"]) for x in rows) <= 1., "motion drift")
    require(max(x["ghost"] for x in rows) < .001, "trailing history")
    require(max(abs(x["bias"]) for x in rows) <= .15, "emission bias")


if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("viewer",type=Path)
    cli.add_argument("output",type=Path)
    cli.add_argument("--vb",type=int,choices=(0,1),default=1)
    cli.add_argument("--motion",type=int,choices=(0,1),default=1)
    run(**vars(cli.parse_args()))
