"""Verify raster inputs, PT isolation, and signal changes at fixed camera/lighting."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, save
from frontier_bsdf import SEEDS
from frontier_lab import Lab, compare_views, heatmap, pixels, read, require
from frontier_materials import make
from frontier_media import media, lighting


def legacy(root, original, decoded, current):
    metrics={}
    for group in ("metalfx", "reblur"):
        runs=[r/(group+"-views") for r in (original,decoded,current)]
        for scene in ("camera0","camera3","wallcamera2","frontier-masked"):
            for view in ("raster","pt","Normal","Noisy","hybrid"):
                label=scene+"-"+view
                key=group+"-"+label
                filename=label+(".png" if view=="raster" else ".pfm")
                entries=[read(r/(label+".json"))["settings"] for r in runs]
                for entry in entries[1:]:
                    require(entry["params"]==entries[0]["params"] and
                            entry["assets"]==entries[0]["assets"], "different inputs for "+key)
                a,b,c=[pixels(r/filename) for r in runs]
                metrics[key]=dict(decoded=heatmap(root,key+"-decode",a,b),
                                  scattering=heatmap(root,key+"-bsdf",b,c),
                                  combined=heatmap(root,key+"-combined",a,c))
                if view in ("raster","Normal"):
                    require(np.array_equal(b,c),"BSDF changed raster semantics on "+key)
                if view in ("pt","Noisy"):
                    require(np.mean((c.max(axis=2)<.001)&(a.max(axis=2)>.1))<=.002,
                            "lost illuminated area on "+key)
    save(root/"legacy.json",metrics)


def local_lights(lab):
    # Two point lights exercise the record stride, the spot tests cone decoding.
    scene = Scene(lab.scenes, "local")
    scene.add(scene.material((.8, .8, .8)), (0, 0, -1), (8, 5, .02))
    ext = "KHR_lights_punctual"
    lights = []
    scene.doc.update(extensionsUsed=[ext], extensions={ext: dict(lights=lights)})
    for i, x in enumerate((-2, 2, 0)):
        light = dict(type="point", intensity=9., color=np.eye(3)[i].tolist(), range=8.)
        if i == 2:
            light.update(type="spot", spot=dict(innerConeAngle=.2, outerConeAngle=.5))
        lights.append(light)
        scene.node(name=f"light{i}", translation=[x, 0, 2], extensions={ext: dict(light=i)})
    scene.finish("Red and green points flank a blue spot on a neutral plane.")
    options = dict(mode="DiagnosticRaster", frontier_aov="Local", point_power=1)
    dark, _ = lab.run("local", "local-disabled", point_lights=0, **options)
    require(not np.any(dark), "local radiance with lights disabled")
    report = {}
    for vb in (0, 1):
        pair = []
        for clustered in (0, 1):
            name = f"local-{vb}-{clustered}"
            image, _ = lab.run("local", name, tvb2=vb, clustered=clustered, **options)
            peaks = image.max(axis=(0, 1))
            report[name] = peaks.tolist()
            require(np.all(peaks > .01), name + " missing point or spot contribution")
            require(image[:, :image.shape[1]//2, 0].sum() > image[:, image.shape[1]//2:, 0].sum()
                    and image[:, :image.shape[1]//2, 1].sum() < image[:, image.shape[1]//2:, 1].sum(),
                    name + " wrong light positions")
            pair.append(image)
        require(np.array_equal(*pair), "clustered and direct light lists disagree")
    save(lab.root / "local-lights.json", report)


def modes(lab):
    local_lights(lab)
    make(lab.scenes)
    media(lab.scenes)
    lighting(lab.scenes,"matte",False,0)
    lighting(lab.scenes,"coat",False,1)
    result={}
    raster={}
    for scene in ("balls","surfaces","plain","slab","thin","matte","coat"):
        a,_=lab.run(scene,scene+"-hw",mode="DiagnosticRaster",tvb2=0)
        b,_=lab.run(scene,scene+"-vb",mode="DiagnosticRaster",tvb2=1)
        raster[scene]=a
        err=heatmap(lab.root,scene+"-raster",a,b)
        require(err["mae"]<.003 and a.max()>.01, scene+" diagnostic mismatch")
        pane=scene in ("slab","thin")
        samples=128 if pane else 16
        pt=dict(mode="PathTracing",pt_samples=samples,pt_bounces=4,pt_seed=57,pt_sky=.3)
        ref,src=lab.run(scene,scene+"-independent",**pt)
        second,dst=lab.run(scene,scene+"-perturbed",**pt,rt_seed=21,rt_cache=1,rt_wavefront=1,
                           rt_reuse="PT",rt_adaptive=1,rt_guiding=1)
        compare_views(dst,src,("seed","spp","denoised","max_bounces"))
        require(np.array_equal(ref,second) and not src["denoised"] and src["spp"]==samples, "PT dependency "+scene)
        h,meta=lab.run(scene,scene+"-raw",rt_seed=57,rt_samples=4,rt_bounces=3,rt_view="Noisy",pt_sky=.3)
        compare_views(meta,src)
        report=dict(raster=err,independent=True,pt_mean=float(ref.mean()),raw_mean=float(h.mean()),
                    raw_vs_pt=heatmap(lab.root,scene+"-transport",h,ref))
        if pane:
            # The moving solar highlight is noisy at four samples. Keep its
            # single-seed residual as well as the converged raw estimate.
            stack=[]
            for seed in SEEDS:
                raw,m=lab.run(scene,scene+"-"+str(seed),rt_seed=seed,rt_samples=8,
                              rt_bounces=3,rt_view="Noisy",pt_sky=.3)
                compare_views(m,src)
                stack.append(raw)
            h=np.mean(stack,axis=0)
            report["averaged_vs_pt"]=heatmap(lab.root,scene+"-multi",h,ref)
            report["seeds"]=SEEDS
            save(lab.root/"modes.json",{**result,scene:report})
            require(np.abs(h-ref).mean()<.04 and .5<ref.mean()<=1.01, scene+" dielectric drift")
        result[scene]=report
        save(lab.root/"modes.json",result)
    require(np.array_equal(raster["matte"],raster["coat"]), "unexpected raster lighting change")
    for key in ("pt_mean","raw_mean"):
        require(abs(result["coat"][key]-result["matte"][key])>.001, key+" coat missing")
    print("Checked three modes on",len(result),"scenes")


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root",type=Path)
    parser.add_argument("--legacy",type=Path,nargs=3,metavar=("A01","B01","B04"))
    args=parser.parse_args()
    if args.legacy:
        args.root.mkdir(parents=True,exist_ok=True)
        legacy(args.root,*args.legacy)
    else:
        modes(Lab(args.viewer,args.root,(193,109)))
