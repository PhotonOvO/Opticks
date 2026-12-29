"""R04. Measure energy, statistical precision and variance before filtering."""
import argparse
from pathlib import Path

import numpy as np
from PIL import Image

from frontier_bsdf import SEEDS, interval
from frontier_fixtures import camera, save
from frontier_lab import Lab, compare_views, heatmap, require
from frontier_restir import reuse_stats, settings, shift_room
from frontier_wavefront import lines

# Absolute scene-linear RGB channel mean tolerances, including the half CI.
# Judge reuse separately against a matched estimator without reuse. Never
# infer equivalence from a non-significant difference or a denoised image.
LIMITS={"whole":(.010,.003), "dark":(.0025,.002), "mirror":(.015,.006), "glass":(.002,.001)}
PT_SPP=256
FRAMES=16
VARIANTS={"off":(0,0), "temporal":(1,0), "spatial":(0,1), "both":(1,1)}


def reference(lab,scene):
    images=[]
    for seed in SEEDS:
        img,meta=lab.run(scene,f"{scene}/pt-{seed}","PathTracing",
                         pt_seed=seed+107,pt_samples=PT_SPP,pt_block=16,pt_bounces=5,pt_sky=0)
        require(meta["spp"]==PT_SPP and not meta["denoised"] and meta["max_bounces"]==5,scene+" PT")
        images.append(img)
    return np.asarray(images,dtype=np.float64),meta


def regions(lab,scene):
    masks={"whole":np.ones(lab.size[::-1],bool)}
    if scene=="shifts":
        for region,view in (("mirror","Metallic"),("glass","Transmission")):
            img,_=lab.run(scene,f"{scene}/{view}Mask",**settings(rt_reuse="Off",rt_frames=1,rt_view=view))
            masks[region]=img[:,:,0]>.9
    else:
        # Define once using disjoint pilot samples, before running any variant.
        pilot,_=lab.run(scene,f"{scene}/pilot","PathTracing",pt_samples=PT_SPP,pt_seed=2,
                        pt_block=16,pt_bounces=5,pt_sky=0)
        y=pilot@np.array([.2126,.7152,.0722])
        masks["dark"]=y<=np.quantile(y,.3)
    for key,mask in masks.items():
        require(mask.mean()>.07,key+" ROI too small")
        Image.fromarray(np.uint8(mask)*255).save(lab.root/scene/(key+"-mask.png"))
    return masks


def capture(lab,scene,ref_meta):
    results={}
    poses=[dict(camera=camera((0,0,6))) for _ in range(FRAMES)]
    for name,(temporal,spatial) in VARIANTS.items():
        images=[]
        for seed in SEEDS:
            tag=f"{scene}/{name}-{seed}"
            frames=lab.run(scene,tag,sequence=poses,**settings(rt_frames=1,rt_bounces=4,
                 rt_samples=1,rt_seed=seed,rt_reuse="PT" if name!="off" else "Off",
                 rt_reuse_temporal=temporal,rt_reuse_spatial=spatial,pt_sky=0))
            for _,meta in frames:
                compare_views(meta,ref_meta)
                require(not any(meta[x] for x in ("rt_cache","rt_guiding","rt_adaptive","denoised",
                        "rt_denoise","rt_upscale")) and meta["max_bounces"]==4 and meta["rt_reuse"]==
                        (2 if name!="off" else 0),tag+" isolation")
            endpoints=lines((lab.root/tag/"render.log").read_text(),"FrontierTerminal")
            require(len(endpoints)>=FRAMES-2 and sum(int(x["lit"]) for x in endpoints)>0,
                    tag+" terminal MIS was not exercised")
            if name!="off":
                rows=reuse_stats(lab,tag)
                for stage,flag in (("temporal",temporal),("spatial",spatial)):
                    require(bool(sum(r[stage] for r in rows))==bool(flag),tag+" missing "+stage)
            images.append(np.stack([img for img,_ in frames]))
        results[name]=np.asarray(images)
    return results



def bounds(samples):
    return [interval(channel) for channel in samples.T]


def audit(root,scene,ref,regions,images,failures):
    ref_mean=ref.mean(axis=0)
    metrics={}
    for label,group in images.items():
        mean=group.mean(axis=(0,1),dtype=np.float64)
        heatmap(root/scene,label+"-pt",mean,ref_mean,gain=12)
    for name,mask in regions.items():
        pt=ref[:,mask]
        pt_rgb=pt.mean(axis=1)
        area=dict(pixels=int(mask.sum()),reference=bounds(pt_rgb),
                  reference_variance=float(pt.var(axis=0,ddof=1).mean()))
        metrics[name]=area
        baseline=images["off"][:,:,mask].mean(axis=(1,2),dtype=np.float64)
        limit,paired=LIMITS[name]
        for label,group in images.items():
            values=group[:,:,mask].astype(np.float64)
            mean=values.mean(axis=(1,2))
            rows=dict(peak=float(values.max()),rgb=bounds(mean),pt_bias=bounds(mean-pt_rgb),added_bias=bounds(mean-baseline),
                      variance=float(values.var(axis=0,ddof=1).mean()),
                      temporal_variance=interval(values.var(axis=1,ddof=1).mean(axis=(1,2))),
                      mse=interval(((values-pt.mean(axis=0))**2).mean(axis=(1,2,3))),
                      mae=float(abs(values.mean(axis=(0,1))-pt.mean(axis=0)).mean()))
            area[label]=rows
            # The box emitter is at most 1. A terminal glossy sample was
            # previously multiplied by a bare 1/lightPdf and reached 76.375.
            if name=="mirror" and rows["peak"]>=4:
                failures.append(dict(scene=scene,mode=label,mirror_peak=rows["peak"],limit=4))
            for key,threshold in (("pt_bias",limit),("added_bias",paired)):
                for channel,item in zip("rgb",rows[key]):
                    if max(map(abs,item["ci95"]))>=threshold:
                        failures.append(dict(scene=scene,region=name,mode=label,metric=key,channel=channel,
                                             interval=item["ci95"],limit=threshold))
            require(rows["variance"]>0 and min(x["mean"] for x in rows["rgb"])>0,
                    scene+" no measured signal "+label)
    return metrics


def run(lab):
    shift_room(lab.scenes)
    failures=[]
    output=dict(limits=LIMITS,seeds=SEEDS,pt_seed_offset=107,pt_samples=PT_SPP,frames=FRAMES,
                path_weight_cap=None,temporal_group_cap=4,epoch=16,
                spatial="Two input groups with pairwise MIS",cache=False,denoising=False,failures=failures)
    for scene in ("shifts","window"):
        masks=regions(lab,scene)
        a,meta=reference(lab,scene)
        b=capture(lab,scene,meta)
        output[scene]=audit(lab.root,scene,a,masks,b,failures)
        save(lab.root/"quality.json",output)
    require(not failures,"95% intervals outside limits "+str(failures[:3]))
    print("2 scenes, 5 regions, 4 configurations and 8 seeds passed")


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root",type=Path)
    args=parser.parse_args()
    run(Lab(args.viewer,args.root,(161,91)))
