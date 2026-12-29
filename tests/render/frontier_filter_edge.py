"""Measure the Sponza floor shadow in matched Mac REBLUR and MetalFX captures.

The patches describe this camera only. Their contrast is diagnostic and never
replaces the full-frame parity tests or changes a threshold.
"""
import argparse
from pathlib import Path
import numpy as np

from frontier_fixtures import save
from frontier_lab import Lab, compare_views, heatmap, require
from frontier_parity import SIZE, DISPLAY, PT, SEEDS, cases, check_log, check_meta
from frontier_preview import assets


# Coordinates in the 320x180 export. Use the same field of view at 960x540.
PATCHES = dict(shadow=(145,146,153,166), sun=(185,146,193,166))


def contrast(rgb):
    h,w,_=rgb.shape
    n=w//SIZE[0]
    require((w,h)==(n*SIZE[0],n*SIZE[1]) and n>0, "unexpected readback size")
    patches={k:float(rgb[n*y:n*v,n*x:n*u].mean(dtype=np.float64)) for k,(x,y,u,v) in PATCHES.items()}
    patches["difference"]=patches["sun"]-patches["shadow"]
    return patches


def measure(lab,scene,seed):
    spec=cases()
    def capture(tag,case,native=False,raw=False):
        folder=str(seed)+"/"+tag
        lab.env["MGIP_FRONTIER_DENOISER"]="metalfx" if native else "reblur"
        rgb,meta=lab.run(scene,folder,mode=case["mode"],**case["settings"])
        check_log((lab.root/folder/"render.log").read_text(),case,native)
        if raw:
            require(meta["channel"]=="Noisy" and not meta["denoised"] and meta["rt_denoise"],
                    "expected the unfiltered signal with the denoiser still scheduled")
        else:
            check_meta(meta,case,"metal",native,0)
        return rgb,meta

    pt=spec["wallcamera2-pt-Beauty"]
    pt["size"]=list(lab.size)
    pt["settings"].update(pt_samples=128,pt_seed=seed)
    ref,info=capture("pt",pt)
    require(info["mode"]==PT, "missing independent reference")
    shots={"pt":ref}
    for name in ("reblur","metalfx"):
        for raw in (False,True):
            case=spec["wallcamera2-rt-Beauty"]
            case["size"]=list(lab.size)
            case["view"]="Noisy" if raw else "Beauty"
            case["settings"].update(rt_seed=seed,rt_view=case["view"])
            tag=name+("-raw" if raw else "")
            rgb,meta=capture(tag,case,name=="metalfx",raw)
            compare_views(meta,info)
            if raw:
                compare_views(meta,filtered,("rt_seed","rt_frames","rays_per_lobe","denoiser",
                                              "rt_wavefront","max_bounces","exposure","tonemap"))
            else:
                filtered=meta
            shots[tag]=rgb
    require(np.array_equal(shots["reblur-raw"],shots["metalfx-raw"]),"filter changed raw lighting")
    shots["raw"]=shots.pop("metalfx-raw")
    del shots["reblur-raw"]
    return {k:dict(contrast(v),full_mae=heatmap(lab.root/str(seed),k+"-vs-pt",ref,v)["mae"])
            for k,v in shots.items()}


def summarize(rows):
    require(len(rows)==len(SEEDS)==8,"incomplete independent streams")
    ref=np.array([x["pt"]["difference"] for x in rows])
    # Student t for 7 degrees of freedom. Compute the interval for the
    # paired difference, including the finite-sample reference uncertainty.
    require(np.all(ref>0),"floor patches no longer straddle the shadow")
    report={}
    for k in rows[0]:
        d=np.array([x[k]["difference"] for x in rows])
        delta=d-ref
        half=2.364624252*float(delta.std(ddof=1))/np.sqrt(len(rows))
        report[k]=dict(contrast=float(d.mean()),variance=float(d.var(ddof=1)),
                       relative=float(d.mean()/ref.mean()),mae=float(np.mean([x[k]["full_mae"] for x in rows])),
                       delta_ci95=[float(delta.mean()-half),float(delta.mean()+half)])
    return report


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer",type=Path)
    parser.add_argument("root",type=Path)
    parser.add_argument("--scene",type=Path,default=Path("out/ddgi-check/wallcamera2.gltf"))
    args=parser.parse_args()
    require(args.scene.name=="wallcamera2.gltf","requires the wallcamera2 shot")
    args.root.mkdir(parents=True,exist_ok=True)
    save(args.root/"protocol.json",dict(inputs=assets(args.scene),patches=PATCHES,base=SIZE,display=DISPLAY,
         seeds=SEEDS,pt_samples=128,settings=cases()["wallcamera2-rt-Beauty"]["settings"]))
    for size in (SIZE,DISPLAY):
        lab=Lab(args.viewer,args.root/str(size[0]),size,args.scene.parent)
        rows=[]
        for seed in SEEDS:
            row=measure(lab,args.scene.stem,seed)
            save(lab.root/str(seed)/"edge.json",row)
            rows.append(row)
            print(size,seed,"paired raw signals identical",flush=True)
        stats=summarize(rows)
        save(lab.root/"summary.json",stats)
        print(size,stats,flush=True)


if __name__=="__main__":
    main()
