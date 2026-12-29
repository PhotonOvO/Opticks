"""A moving black shutter covers and reveals a constant emitter at native resolution."""
from argparse import ArgumentParser
from pathlib import Path

import numpy as np

from frontier_fixtures import camera, Scene, save
from frontier_lab import Lab, require


def run(viewer, output):
    scenes = output/"scenes"
    scenes.mkdir(parents=True,exist_ok=False)
    fixture = Scene(scenes,"shutter")
    fixture.doc["cameras"][0]["perspective"]["aspectRatio"]=16/9
    fixture.add(fixture.material((0.,)*3,emit=(1.,.5,.25)),(0,0,-.05),(24,16,.1))
    # A black conductor cannot receive diffuse illumination from behind.
    node = fixture.add(fixture.material((0.,)*3,0.,1.),(-1,0,1.99),(.6,10,.02))
    fixture.finish("Moving foreground and disoccluded emissive plane",node)
    lab = Lab(viewer,output,(320,180),scenes)
    seq = []
    for i in range(48):
        x = -1+min(16,max(0,i-11))*.125
        eye = 2. if 32<=i<40 else 0.
        seq.append(dict(camera=camera((eye,0,6),(eye,0,0)),cut=i in (32,40),
                        translations=[dict(node=node,xyz=[x,0,1.99])]))
    report = dict(runs={},failures=[])
    scale = 90/np.tan(np.pi/8)/4
    for vb in (0,1):
        shots = lab.run("shutter",f"shutter-{vb}",sequence=seq,tvb2=vb,cycles_lights=1,
                        rt_frames=1,rt_samples=4,rt_bounces=3,rt_motion=1)
        require(len(shots)==len(seq),"missing shutter frames")
        last = None
        records = report["runs"][str(vb)] = []
        for i,(rgb,m) in enumerate(shots):
            require(m["tvb2_active"]==bool(vb) and m["camera_cut_serial"]==int(i>=32)+int(i>=40)
                    and m["denoised"] and m["denoiser"]=="MTL4FXTemporalDenoisedScaler"
                    and (m["render_width"],m["render_height"])==(320,180)
                    and np.isfinite(rgb).all(),"wrong reconstruction")
            center = 160+scale*(seq[i]["translations"][0]["xyz"][0]-seq[i]["camera"][12])
            dist = abs(np.arange(320)+.5-center)-scale*.3
            covered = dist < -1
            reveal = (dist>1) if last is None else (dist>1)&last
            if i in (*range(12,28),32,40):
                require(reveal.any(),"missing reveal")
            dark = float(abs(rgb[:,covered,0]).mean())
            lost = float(abs(1-rgb[:,reveal,0]).mean()) if reveal.any() else 0.
            mean = float(rgb[:,:,0].mean())
            flicker = abs(mean/records[-1]["mean"]-1) if i and np.array_equal(last,covered) else 0.
            records.append(dict(dark=dark,lost=lost,mean=mean,flicker=flicker))
            if dark>.001 or lost>.001 or flicker>.05:
                report["failures"].append([vb,i])
            last = covered
        save(output/"reveal.json",report)
    require(not report["failures"],str(report["failures"]))


if __name__=="__main__":
    cli=ArgumentParser(description=__doc__)
    cli.add_argument("viewer",type=Path)
    cli.add_argument("output",type=Path)
    run(**vars(cli.parse_args()))
