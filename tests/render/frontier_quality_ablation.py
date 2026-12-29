"""Paired raw-signal ablations with an independent Cycles reference."""
from argparse import ArgumentParser
from pathlib import Path

import numpy as np

from frontier_fixtures import save
from frontier_lab import Lab, require
from frontier_quality_compare import camera_pose, load
from frontier_quality_suite import digest, read
from frontier_wavefront import lines

STEPS = 32
SEEDS = (31,103)
VARIANTS = {
    "control": {},
    "gi": dict(rt_reuse="GI"),
    "temporal": dict(rt_reuse="PT",rt_reuse_spatial=0),
    "spatial": dict(rt_reuse="PT",rt_reuse_temporal=0),
    "reuse": dict(rt_reuse="PT"),
    "cache": dict(rt_cache=1),
    "guiding": dict(rt_guiding=1),
    "adaptive": dict(rt_adaptive=1),
    "combined": dict(rt_reuse="PT",rt_cache=1,rt_guiding=1,rt_adaptive=1)
}


def workload(log, opts):
    budgets = lines(log,"FrontierBudget")
    require(len(budgets)==STEPS and all(float(r["scale"])==1 and int(r["rays"])==4
            and int(r["missing"])==0 and float(r["gpu_ms"])>0 for r in budgets), "budget changed")
    timers = [float(r["gpu_ms"]) for r in budgets[8:]]
    result = dict(p95=float(np.percentile(timers,95)))
    if "adaptive_deferred" in budgets[0]:
        deferred = sum(int(r["adaptive_deferred"]) for r in budgets)
        require(bool(deferred)==bool(opts.get("rt_reuse") and opts.get("rt_adaptive")),
                "unmatched replay allocation")
        result["adaptive_deferred"] = deferred
    for tag, fields in (("FrontierRT",("cache_hits","reduced")),
                        ("FrontierPaths",("guided_draws",)),
                        ("FrontierRays",("first","second","third","shadow")),
                        ("FrontierReuse",("temporal","spatial","validated","rays","shadows"))):
        records = lines(log,tag,fields[0])
        require(len(records)==STEPS or (not records and tag=="FrontierReuse" and
                not opts.get("rt_reuse")), "incomplete log "+tag)
        for field in fields:
            result[field] = sum(int(row[field]) for row in records)
    result["queries"] = sum(result[k] for k in ("first","second","third","shadow","rays","shadows"))
    required = []
    if opts.get("rt_reuse"):
        required.append("validated")
        if opts.get("rt_reuse_temporal",1):
            required.append("temporal")
        if opts.get("rt_reuse_spatial",1):
            required.append("spatial")
    for opt, metric in (("rt_cache","cache_hits"),("rt_guiding","guided_draws"),("rt_adaptive","reduced")):
        if opts.get(opt):
            required.append(metric)
    result["inactive"] = [k for k in required if not result[k]]
    return result


def reverse_ratios(on, off):
    require(len(on["runs"])==len(off["runs"])==len(SEEDS), "unpaired ablation")
    return {k:float(np.mean([a[k]/b[k] for a,b in zip(on["runs"],off["runs"])]))
            for k in ("mse","queries","flicker","p95")}


def run(root, viewer, output, variants, native_aa=False, reverse=False):
    scenes = root/"F01/scenes/cornell"
    source = scenes/"cornell.gltf"
    pose = np.eye(4)
    pose[:3] = camera_pose(load(source))[[0,2,1]]
    pose[2] *= -1
    reference = []
    for seed in (4111,12345):
        path = root/"P05/depth-cycles/4"/f"cycles-{seed}.exr"
        info = load(path.with_suffix(".json"))
        require(info["seed"]==seed and info["samples"]>=1024 and not info["denoised"]
                and info["bounces"]==4 and info["sha256"]==digest(source)
                and info["exr_sha256"]==digest(path), "reference mismatch")
        reference.append(read(path))
    lum = np.array([.2126,.7152,.0722])
    target = np.mean(reference,axis=0)
    y = float((target@lum).mean())
    require(y>0 and abs(((reference[0]-reference[1])@lum).mean())<.01*y,"noisy reference")
    output.mkdir(parents=True,exist_ok=False)
    lab = Lab(viewer,output,(160,90),scenes=scenes)
    lab.env["MGIP_FRONTIER_JITTER_LIGHTING"] = str(int(native_aa))
    sequence = None
    report = dict(viewer=digest(viewer),variants={},failures=[])
    cases = {key:VARIANTS[key] for key in ("control",*variants)}
    if reverse:
        cases["combined"] = VARIANTS["combined"]
        for key in VARIANTS["combined"]:
            cases["without_"+key] = {k:v for k,v in VARIANTS["combined"].items() if k!=key}
    for variant,opts in cases.items():
        rows = []
        previous = None
        for seed in SEEDS:
            key = f"{variant}-{seed}"
            frames = lab.run("cornell",key,sequence=[dict(camera=pose.T.flatten().tolist())]*STEPS,
                             rt_view="Noisy",rt_frames=1,rt_bounces=3,rt_samples=4,rt_motion=0,
                             rt_seed=seed,cycles_lights=1,tvb2=1,**opts)
            require(len(frames)==STEPS and all(not m["denoised"] and m["channel"]=="Noisy"
                    and m["rt_reuse_validate"] and m["rays_per_lobe"]==4 and m["max_bounces"]==3
                    for _,m in frames), "wrong stream")
            offsets = [row["jitter"] for row in lines((output/key/"render.log").read_text(),
                                                      "FrontierRT","jitter")]
            sequence = sequence or offsets
            require(len(offsets)==32 and offsets==sequence and
                    (len(set(offsets))>=16 if native_aa else set(offsets)=={"0.00000,0.00000"}),
                    "inconsistent primary coverage")
            report["jitter"] = sequence
            images = np.asarray([im for im,_ in frames],dtype=float)
            row = workload((output/key/"render.log").read_text(),opts)
            mean = images.mean(axis=0)
            row.update(bias=float((mean@lum).mean()/y-1),mse=float(np.mean((mean-target)**2)),
                       variance=float(images.var(axis=0).mean()),
                       flicker=float(np.abs(np.diff(images[8:],axis=0)).mean()))
            if previous is not None:
                # Compare only captures at identical subpixel offsets. A
                # moving silhouette in the AA sequence is not path noise.
                pair_variance = float(np.square(previous-images).mean()*.5)
                mean_variance = float(np.square(previous.mean(axis=0)-mean).mean()*.5)
            previous = images
            rows.append(row)
            if row["inactive"] or abs(row["bias"])>.05:
                report["failures"].append(key)
        result = report["variants"][variant] = dict(settings=opts,runs=rows,
                    pair_variance=pair_variance,mean_variance=mean_variance)
        if variant!="control":
            control = report["variants"]["control"]["runs"]
            ratios = {key:float(np.mean([b[key]/a[key] for a,b in zip(control,rows)]))
                      for key in ("mse","variance","flicker","queries","p95")}
            for key in ("pair_variance","mean_variance"):
                ratios[key] = result[key]/report["variants"]["control"][key]
            result["relative"] = ratios
            if ratios["mse"]>=1 and ratios["queries"]>=1:
                report["failures"].append(variant+" no demonstrated benefit")
        save(output/"ablation.json",report)
    if reverse:
        report["reverse"] = {}
        for key in VARIANTS["combined"]:
            full = report["variants"]["combined"]
            partial = report["variants"]["without_"+key]
            ratios = reverse_ratios(full,partial)
            report["reverse"][key] = ratios
            if ratios["mse"]>=1 and ratios["queries"]>=1:
                report["failures"].append(key+" no demonstrated combined benefit")
        save(output/"ablation.json",report)
    require(not report["failures"], str(report["failures"]))


if __name__=="__main__":
    parser = ArgumentParser(description=__doc__)
    for key in ("root","viewer","output"):
        parser.add_argument(key,type=Path)
    parser.add_argument("--variants",choices=VARIANTS,nargs="+",default=list(VARIANTS))
    parser.add_argument("--reverse",action="store_true")
    parser.add_argument("--native-aa",action="store_true")
    run(**vars(parser.parse_args()))
