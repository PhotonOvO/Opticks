"""Validate KHR_materials_specular factors against dielectric normal-incidence reflectance."""
from pathlib import Path
import sys

import numpy as np

from frontier_fixtures import Scene, save
from frontier_lab import Lab, require
from frontier_materials import panel, sample


def run(viewer, root):
    root.mkdir(parents=True,exist_ok=False)
    lab = Lab(viewer,root,(321,181))
    f=Scene(lab.scenes,"specular")
    expected=[]
    for i,(strength,color,metal) in enumerate([
        (0.,[1]*3,0.),(.08,[1]*3,0.),(1.,[2]*3,0.),(.5,[.25,.5,1],0.),(.5,[1]*3,.5)]):
        ext={"KHR_materials_specular":dict(specularFactor=strength,specularColorFactor=color)}
        m=f.material((.25,)*3,.5,metal,extensions=ext)
        panel(f,m,(i-2)*1.6,0)
        expected.append(.04*strength*np.array(color)*(1-metal)+.25*metal)
    f.finish("F0 including factor, tint and metallic blend")
    report = {}
    for name,extra in [("pt",dict(mode="PathTracing",pt_aov="F0",pt_samples=1)),
                       ("hardware",dict(tvb2=0)),("vb",dict(tvb2=1)),("bin",dict(tvb2=1,vb_materials=1))]:
        if name!="pt":
            extra.update(rt_view="F0",rt_frames=1,rt_samples=1)
        image,_=lab.run("specular",name,**extra)
        values=np.array([sample(image,(i-2)*1.6,0) for i in range(5)])
        errors=np.max(abs(values-expected),axis=1)
        report[name]=dict(values=values.tolist(),max_error=errors.tolist())
        save(root/"f0.json",report)
    require(all(max(r["max_error"])<=.003 for r in report.values()),"incorrect dielectric F0")


if __name__=="__main__":
    run(Path(sys.argv[1]),Path(sys.argv[2]))
