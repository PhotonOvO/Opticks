"""Layer/medium regression. Analytic references are computed in scene units."""
import argparse
import math
import subprocess
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, camera, save
from frontier_lab import Lab, require, read
from frontier_bsdf import SEEDS, interval
from frontier_materials import capture, panel, sample, texture


def glass(f, ior=1.5, tint=(1, 1, 1), rough=.045, thick=1, transmission=1):
    ext = {"KHR_materials_transmission": dict(transmissionFactor=transmission),
           "KHR_materials_ior": dict(ior=ior)}
    if thick:
        ext["KHR_materials_volume"] = dict(thicknessFactor=thick, attenuationDistance=1,
                                               attenuationColor=list(tint))
    return f.material((1,1,1), rough=rough, doubleSided=True, extensions=ext)


def media(root):
    f = Scene(root, "coating")
    mask = texture(f, "transmission", [64, 255, 0, 255])
    coat = texture(f, "coat", [192, 128, 0, 255])
    thick = texture(f, "thickness", [255, 96, 0, 255])
    tilt = texture(f, "normal", [175, 128, 234, 255])
    ext = {"KHR_materials_transmission": dict(transmissionFactor=.8, transmissionTexture=mask),
           "KHR_materials_clearcoat": dict(clearcoatFactor=.7, clearcoatTexture=coat,
                                          clearcoatRoughnessFactor=.6, clearcoatRoughnessTexture=coat,
                                          clearcoatNormalTexture=dict(**tilt, scale=.5)),
           "KHR_materials_ior": dict(ior=1.33),
           "KHR_materials_volume": dict(thicknessFactor=2., thicknessTexture=thick,
                                        attenuationDistance=2, attenuationColor=[.25,.5,1])}
    panel(f, f.material((1,1,1), extensions=ext), 0,0)
    f.finish("Linear channel masks multiply the respective factors")
    for label in ("slab","nested","rough","thin","untinted","tir"):
        f=Scene(root,label)
        mat=glass(f, tint=(1,1,1) if label in ("untinted","thin","tir") else (.5,.75,1),
                  rough=.45 if label=="rough" else .045, thick=0 if label=="thin" else 1)
        if label=="tir":
            f.add(mat, size=(60,60,1))
            f.doc["nodes"][0]["matrix"]=camera((0,0,0),(math.sqrt(3),0,1))
        elif label=="thin":
            f.doc["nodes"][panel(f, mat, 0,0)]["scale"]=[10,10,1]
        else:
            f.add(mat, size=(10,10,1))
            if label=="nested":
                f.add(glass(f, ior=1.2, tint=(.25,1,.5)), size=(9,9,.4))
        if label!="tir":
            f.add(f.material((0,0,0), emit=(1,1,1)), (0,0,-2), (20,20,.05))
        f.finish("Uniform emitter behind planar interfaces, or an internal ray above the critical angle")


def lighting(root, name, obscured, coat=None):
    f = Scene(root,name)
    lights="KHR_lights_punctual"
    f.doc.update(extensionsUsed=[lights],extensions={lights:dict(lights=[
        dict(type="directional",intensity=2049,color=[1,1,1])])})
    angle=.65 if coat is None else .2
    f.node(name="sun", rotation=[0,math.sin(angle/2),0,math.cos(angle/2)], extensions={lights:dict(light=0)})
    matte=f.material((.4,)*3, rough=.65)
    if coat is not None:
        matte=f.material((.04,)*3,rough=.78,extensions={
            "KHR_materials_clearcoat":dict(clearcoatFactor=coat,clearcoatRoughnessFactor=.35)})
    f.add(matte,size=(8,5,.02))
    if obscured:
        f.add(glass(f,tint=(.25,.5,1)),(2*math.tan(angle),0,2),(1.8,2,.5))
    f.finish("Dielectric between receiver and sun, or coated reflection")


def verify(lab,report):
    def measure(name,v,expected,limit):
        v=np.array(v)
        error=float(np.max(np.abs(v-expected)))
        report[name]=dict(measured=v.tolist(),expected=np.asarray(expected).tolist(),error=error,limit=limit)
        save(lab.root/"media.json",report)
        require(error<=limit, f"{name} measured {v}, expected {expected}, max error {error}")
    def probe(scene,channel,seed=0):
        return lab.run(scene,scene+"-"+channel+"-"+str(seed),mode="PathTracing",pt_samples=1,
                       pt_aov=channel,pt_seed=seed)[0]
    def center(a):
        h,w=a.shape[:2]
        return a[h//2,w//2]
    def region(a):
        h,w=a.shape[:2]
        return a[h//2-7:h//2+8,w//2-10:w//2+11].mean(axis=(0,1))
    for name in ("slab","nested","thin","untinted"):
        depth=2 if name=="nested" else 0 if name=="thin" else 1
        measure(name+"-stack",center(probe(name,"Boundary")),[depth,0,max(depth*2,1)],0)
        # Compare several noncentral pixels with analytic Snell directions.
        first=probe(name,"Refracted")
        h,w=first.shape[:2]
        coords=[(w//2+dx,h//2+dy) for dx,dy in [(-35,0),(-12,-7),(0,0),(12,7),(35,0)]]
        rays=np.array([[x-w//2,h//2-y,-.5*h/math.tan(math.pi/8)] for x,y in coords])
        rays/=np.linalg.norm(rays,axis=1,keepdims=True)
        out=rays.copy()
        if name!="thin":
            out[:,:2]/=1.5
            out[:,2]=-np.sqrt(1-np.sum(out[:,:2]**2,axis=1))
        measure(name+"-entry",[first[y,x] for x,y in coords],out,.001)
        last=probe(name,"ExitRay")
        measure(name+"-exit",[last[y,x] for x,y in coords],rays,.001)
    measure("tir",center(probe("tir","Refracted")),[math.sqrt(.75),0,-.5],.001)
    measure("tir-stack",center(probe("tir","Boundary")),[0,0,-1],0)
    measure("tir-blocked",center(probe("tir","Transmittance")),0,0)
    tint=np.array([.5,.75,1])
    inner=np.array([.25,1,.5])
    slab=.96**2*tint
    nested=.96**2*(1-((1.5-1.2)/(1.5+1.2))**2)**2*tint**.6*inner**.4
    for scene,expected in [("slab",slab),("untinted",.96**2),("nested",nested),("thin",.96)]:
        measure(scene+"-shadow",center(probe(scene,"Transmittance")),expected,.002)

    # Two independent estimators. Analytic checks use the central region of
    # parallel interfaces. Full-frame MSE and means remain in the report.
    lab.size=(99,61)
    for scene,expected in [("untinted",.96**2),("slab",slab),("nested",nested),("thin",.96),("rough",None)]:
        rows=[]
        for seed in SEEDS:
            a,_=lab.run(scene,f"{scene}-pt-{seed}", mode="PathTracing",pt_bounces=6,pt_samples=32,pt_seed=seed)
            b,_=lab.run(scene,f"{scene}-hy-{seed}",rt_view="Noisy",rt_bounces=4,rt_samples=8,
                        rt_seed=seed,rt_frames=1)
            rows.append([*region(a),*region(b),a.mean(),b.mean(),np.mean((a-b)**2)])
        rows=np.asarray(rows)
        stats=[interval(col) for col in rows.T]
        report[scene+"-samples"]=dict(pt_rgb=stats[:3],hybrid_rgb=stats[3:6],pt=stats[6],
                                      hybrid=stats[7],mse=stats[8],seeds=SEEDS)
        mean=rows.mean(axis=0)
        measure(scene+"-parity",mean[3:6],mean[:3],.035)
        if expected is not None:
            measure(scene+"-pt",mean[:3],expected,.025)
            measure(scene+"-hy",mean[3:6],expected,.025)
        else:
            require(0<mean[0]<mean[1]<mean[2]<.92,"rough transmission missing")
            dirs=probe("rough","Refracted")
            spread=float(np.std(dirs[24:37,43:56,0]))
            require(.04<spread<.3, "rough refraction not spread")
            report["microfacet_spread"]=spread
        save(lab.root/"media.json",report)

    lab.size=(193,109)
    for mode,opts in (("PathTracing", dict(pt_samples=16,pt_bounces=1)),
                      ("HybridRT", dict(rt_view="DirectDiffuse",rt_frames=1))):
        a,b=[lab.run(name,mode+name,mode=mode,**opts)[0] for name in ("sun","occluded")]
        ci=math.cos(.65)
        ct=math.sqrt(1-(math.sin(.65)/1.5)**2)
        fresnel=.5*(((ci-1.5*ct)/(ci+1.5*ct))**2+((ct-1.5*ci)/(ct+1.5*ci))**2)
        require(np.min(region(a))>.01,"missing directional light")
        measure(mode+"-colored",region(b)/region(a),np.array([.25,.5,1])**(.5/ci)*(1-fresnel)**2,.02)
        if mode=="HybridRT":
            opts=dict(rt_view="DirectSpecular",rt_frames=1)
        a,b=[lab.run(name,mode+name,mode=mode,**opts)[0] for name in ("matte","clearcoat")]
        diff=float(region(b).mean()-region(a).mean())
        report[mode+"-coat"]=diff
        save(lab.root/"media.json",report)
        require(diff>.02, "missing coat reflection")
    # Invalid volume extension must still be rejected before upload.
    bad=read(lab.scenes/"coating.gltf")
    bad["materials"][0]["extensions"]["KHR_materials_volume"]["thicknessFactor"]=-.01
    save(lab.scenes/"invalid.gltf",bad)
    try:
        lab.run("invalid","invalid")
    except subprocess.CalledProcessError:
        require("thicknessFactor" in (lab.root/"invalid"/"render.log").read_text(), "wrong rejection")
    else:
        raise ValueError("negative thickness accepted")
    report["negative_thickness"]="rejected"
    save(lab.root/"media.json",report)
    print("Validated layered response, medium transitions, transmission, and analytic shadows")


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root", type=Path)
    args=parser.parse_args()
    lab=Lab(args.viewer,args.root,(193,109))
    media(lab.scenes)
    for name,covered,c in [("sun",False,None),("occluded",True,None),("matte",False,0),("clearcoat",False,1)]:
        lighting(lab.scenes,name,covered,c)
    maps=capture(lab,"coating",["Transmission","F0","Layers","Interface"])
    for path,m in maps.items():
        expected={"Transmission":.8*64/255, "F0":((1.33-1)/(1.33+1))**2,
                  "Layers":[.7*192/255,.6*128/255,2*96/255],
                  "Interface":[1.33,math.log(2),.5*(175/255*2-1)]}
        for channel,v in expected.items():
            a=sample(m[channel],0,0)
            require(np.max(np.abs(a-v))<.003,f"{path} {channel} {a}, expected {v}")
    verify(lab,{})


if __name__=="__main__":
    main()
