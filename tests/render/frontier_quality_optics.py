"""Measure the straight next-event estimator on glass slabs and wedges."""
from argparse import ArgumentParser
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, box, save
from frontier_lab import Lab, require
from frontier_quality_panels import LIGHT


def create(folder, name, slope, rough, ior=1.5):
    f = Scene(folder,name)
    angle = .5
    f.doc.update(extensionsUsed=[LIGHT],extensions={LIGHT:dict(lights=[
        dict(type="directional", intensity=683, color=[1,1,1])])})
    f.node(name="source",rotation=[0,np.sin(angle/2),0,np.cos(angle/2)],
           extensions={LIGHT:dict(light=0)})
    f.add(f.material((.5,)*3,.8),(0,0,-.05),(16,16,.1))
    if slope is not None:
        vertices, indices = box()
        v = np.array(vertices,dtype="<f4")
        v[:,2] *= .4
        top = v[:,2]>0
        v[top,2] += slope*v[top,0]
        v[v[:,5]>.5,3:6] = np.array([-slope,0,1])/np.hypot(slope,1.)
        attrs = dict(POSITION=f.accessor(v[:,:3]),NORMAL=f.accessor(v[:,3:6]),
                     TEXCOORD_0=f.accessor(v[:,6:]))
        f.geometry["wedge"] = dict(attributes=attrs,indices=f.accessor(np.array(indices,dtype="<u4")))
        glass = f.material((1.,)*3,rough,doubleSided=True,extensions={
            "KHR_materials_transmission":dict(transmissionFactor=1.),
            "KHR_materials_ior":dict(ior=ior),
            "KHR_materials_volume":dict(thicknessFactor=.4)})
        f.add(glass,(2*np.tan(angle),0,2),kind="wedge")
    f.finish("Validate only the straight connection, not redirected caustic energy")


def run(viewer, output):
    folder = output/"scenes"
    folder.mkdir(parents=True,exist_ok=False)
    lab = Lab(viewer,output,(160,90),scenes=folder)
    report = {}
    for name, slope, rough, ior in (("open",None,0.,1.),("flat",0.,0.,1.5),
                                    ("wedge",.18,0.,1.5),("matched",.18,0.,1.),
                                    ("rough",.18,.9,1.5)):
        create(folder,name,slope,rough,ior)
        image, _ = lab.run(name,name,rt_frames=8,rt_motion=0,rt_samples=4,
                           rt_view="DirectDiffuse",cycles_lights=1)
        energy = float(image[43:47,78:82].mean())
        if slope is None:
            base = energy
            require(base>0,"no direct light")
        report[name] = energy/base
        save(output/"optics.json",report)
    ci = np.cos(.5)
    ct = np.sqrt(1-(np.sin(.5)/1.5)**2)
    fr = .5*(((ci-1.5*ct)/(ci+1.5*ct))**2+((ct-1.5*ci)/(ct+1.5*ci))**2)
    require(abs(report["flat"]-(1-fr)**2)<.01, "parallel slab attenuation")
    require(report["wedge"]<.001, "unbent delta connection through prism")
    require(abs(report["matched"]-1)<.01 and report["rough"]>0, "lost supported paths")


if __name__=="__main__":
    cli=ArgumentParser(description=__doc__)
    cli.add_argument("viewer",type=Path)
    cli.add_argument("output",type=Path)
    run(**vars(cli.parse_args()))
