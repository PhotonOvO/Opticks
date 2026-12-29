"""Track a virtual area emitter in a planar mirror, including history resets."""
from argparse import ArgumentParser
from pathlib import Path

import numpy as np

from frontier_fixtures import camera, Scene, save
from frontier_lab import Lab, require
from frontier_quality_suite import digest


def run(viewer, output):
    scenes = output/"scenes"
    scenes.mkdir(parents=True,exist_ok=False)
    fixture = Scene(scenes,"mirror")
    fixture.doc["cameras"][0]["perspective"]["aspectRatio"]=16/9
    fixture.add(fixture.material((1.,)*3,0.,1.),(0,0,-.05),(24,16,.1))
    # Behind the camera, visible only via the mirror. The front face of
    # the light is reflected at z=-7, independent of the eye translation.
    emitter = fixture.add(fixture.material((0.,)*3,emit=(1.,.5,.25)),(-2,0,7.001),(1,1,.002))
    fixture.finish("Planar specular reflection of a moving emitter",emitter)
    lab = Lab(viewer,output,(320,180),scenes)
    frames = []
    for i in range(64):
        x = -2+min(16,max(0,i-15))*.25
        eye = 3 if 40<=i<52 else 0
        frames.append(dict(camera=camera((eye,0,6),(eye,0,0)),cut=i in (40,52),
                           translations=[dict(node=emitter,xyz=[x,0,7.001])]))
    report = dict(viewer=digest(viewer),runs={},failures=[])
    scale = 90/np.tan(np.pi/8)/13
    cols = np.arange(320)+.5
    rows = np.arange(180)+.5
    for vb in (0,1):
        shots = lab.run("mirror",f"mirror-{vb}",sequence=frames,tvb2=vb,cycles_lights=1,
                        rt_frames=1,rt_samples=4,rt_bounces=3,rt_motion=1)
        require(len(shots)==len(frames),"incomplete mirror sequence")
        records = report["runs"][str(vb)] = []
        for i,(rgb,m) in enumerate(shots):
            require(m["denoised"] and m["denoiser"]=="MTL4FXTemporalDenoisedScaler"
                    and m["camera_cut_serial"]==int(i>=40)+int(i>=52)
                    and m["tvb2_active"]==bool(vb) and m["rt_motion"]
                    and m["render_width"]==320 and m["render_height"]==180,"wrong path")
            center = 160+scale*(frames[i]["translations"][0]["xyz"][0]-frames[i]["camera"][12])
            y = rgb[:,:,0].astype(float)
            mass = float(y.sum())
            require(mass>0 and np.isfinite(y).all() and y.min()>=0,"invalid reflection")
            halo = (abs(cols-center)>scale*.5+2) | (abs(rows[:,None]-90)>scale*.5+2)
            drift = float(np.hypot(y.sum(axis=0)@cols/mass-center,y.sum(axis=1)@rows/mass-90))
            ghost = float(y[halo].sum()/mass)
            bias = mass/(scale*scale)-1
            flicker = abs(bias-records[-1]["bias"]) if i in (*range(8,16),*range(35,40),
                                                               *range(45,52),*range(57,64)) else 0.
            records.append(dict(frame=i,drift=drift,ghost=ghost,bias=bias,flicker=flicker))
            if drift>1 or ghost>=.001 or abs(bias)>.15 or flicker>.05:
                report["failures"].append([vb,i])
        save(output/"mirror.json",report)
    require(not report["failures"],str(report["failures"]))


if __name__=="__main__":
    cli=ArgumentParser(description=__doc__)
    cli.add_argument("viewer",type=Path)
    cli.add_argument("output",type=Path)
    run(**vars(cli.parse_args()))
