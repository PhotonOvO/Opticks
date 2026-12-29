"""Confirm Noisy-channel dark regions with previously unused random streams.

Keep the discovery report intact. Reconstruct its masks from the source images
before taking more samples, then test all pixels and every preselected region.
Center-sampled PT isolates coverage. Only ordinary PT is the quality reference.
"""
import argparse
from pathlib import Path

import numpy as np
from PIL import Image

from frontier_dark_regions import DISPLAY, PT, SEEDS, describe, interval, lost
from frontier_fixtures import save
from frontier_lab import Lab, compare_views, heatmap, read, require
from frontier_preview import assets, digest, pixels
from frontier_wavefront import lines


CONFIRM = (503, 911, 1637, 2903, 4657, 6089, 8111, 12197)
SAMPLES = 512
PROBES = ("inline", "fixed", "fresh", "reference", "center")


def discovery(lab, model, root):
    doc = read(root/"regions.json")
    require(tuple(doc["seeds"]) == tuple(SEEDS) and len(set(CONFIRM)) == 8 and
            not set(CONFIRM).intersection([0, *SEEDS]), "overlapping discovery streams")
    require(read(root/"invocation.json")["viewer"] == digest(lab.viewer), "different viewer")
    baseline = read(root/"0/inline/image.pfm.json")
    inputs = assets(model)
    mean = {}
    for label in ("inline", "reference", "pixel-center"):
        total = np.zeros((*DISPLAY[::-1], 3), np.float64)
        for seed in SEEDS:
            path = root/str(seed)/label
            meta = read(path/"image.pfm.json")
            compare_views(meta, baseline)
            require(read(path/"request.json")["inputs"] == inputs, "different assets")
            require(meta["rt_seed" if label == "inline" else "seed"] == seed, "different stream")
            if label == "inline":
                require(meta["channel"] == "Noisy" and not meta["denoised"], "invalid selection")
            else:
                require(meta["mode"] == PT and meta["converged"] and meta["spp"] == 64 and
                        meta.get("pt_diagnostic_terms", 0) == (16 if label == "pixel-center" else 0),
                        "invalid discovery reference")
            total += pixels(path/"image.pfm")
        mean[label] = total/len(SEEDS)
    jitter = lost(mean["reference"], mean["inline"])
    center = lost(mean["pixel-center"], mean["inline"])
    masks = {"jitter":jitter, "center":center, "both":jitter & center,
             "jitter_only":jitter & ~center, "center_only":center & ~jitter}
    for key, mask in masks.items():
        require(np.array_equal(mask, np.asarray(Image.open(root/("dark-"+key+".png")))>0) and
                describe(mask)["pixels"] == doc["coverage"][key]["pixels"], "altered region "+key)
    xys = read(root/"first-hits.json")["xy"]
    require(np.array_equal(np.argwhere(jitter | center)[:, ::-1], np.asarray(xys).reshape(-1,2)),
            "first-hit positions changed")
    return baseline, doc["config"], masks, jitter | center


def trace(lab, model, seed, name, base, config):
    folder = f"{seed}/{name}"
    if name in ("reference", "center"):
        diagnostic = name == "center"
        if diagnostic:
            lab.env["MGIP_REF_TERMS"] = "16"
        try:
            image, meta = lab.run(model.stem, folder, mode=PT, pt_sky=.3, pt_seed=seed,
                                  pt_samples=SAMPLES, pt_bounces=4, pt_block=16)
        finally:
            lab.env.pop("MGIP_REF_TERMS", None)
        compare_views(meta, base)
        require(meta["converged"] and meta["spp"] == SAMPLES and meta["max_bounces"] == 4 and
                meta["samples_per_dispatch"] == 16 and not meta["denoised"] and
                meta.get("pt_diagnostic_terms", 0) == (16 if diagnostic else 0),
                "missing 512 spp or incorrect diagnostic")
    else:
        opts = dict(config, pt_sky=.3, rt_seed=seed, rt_wavefront=0)
        if name != "inline":
            opts.update(rt_samples=8, rt_adaptive=0)
        if name == "fresh":
            opts.update(rt_reuse="Off", rt_guiding=0)
        image, meta = lab.run(model.stem, folder, **opts)
        compare_views(meta, base, ("channel","denoiser","tvb2_active","vb_materials","rt_frames",
                                   "max_bounces","rt_wavefront","rt_cache","rt_motion","rt_upscale"))
        require(meta["channel"] == "Noisy" and not meta["denoised"] and meta["rt_frames"] == 8 and
                meta["rays_per_lobe"] == opts["rt_samples"] and meta["rt_adaptive"] == (name == "inline")
                and meta["rt_reuse"] == (0 if name == "fresh" else 2)
                and meta["rt_guiding"] == (name != "fresh"), "wrong HybridRT settings")
        log = (lab.root/folder/"render.log").read_text()
        rows = lines(log, "FrontierBudget")
        require(len(rows) == 8 and all(r["status"] == "disabled" for r in rows), "changing budget")
        for r in rows:
            for key in ("diffuse","specular"):
                bins = list(map(int, r[key].split(",")))
                require(len(bins) == 8 and sum(bins) == int(np.prod(DISPLAY)), "missing samples")
                if name != "inline":
                    require(bins[-1] == sum(bins), "inconsistent eight-ray control")
        path = lines(log,"FrontierPaths")
        if name != "fresh":
            require(len(path) == 8 and any(int(r["visible"]) for r in path) and
                    any(int(r["guided_draws"]) for r in path), "missing reuse or guiding")
    return image


def summarize(lab, regions, union, data, means):
    report = {"seeds":list(CONFIRM), "samples_per_seed":SAMPLES, "regions":{}, "views":{}}
    for region, mask in regions.items():
        entry = report["regions"][region] = dict(**describe(mask))
        if not mask.any():
            continue
        for name in PROBES:
            samples = data[name][:,mask[union]]
            values = samples.mean(axis=(1,2))
            entry[name] = {"mean":interval(values), "variance":float(values.var(ddof=1)),
                           "per_seed":values.tolist()}
            for ref in ("reference","center"):
                reference = data[ref][:,mask[union]]
                entry[name]["minus_"+ref] = interval(values-reference.mean(axis=(1,2)))
    for name in PROBES[:3]:
        comparisons = report["views"][name] = {}
        for key in ("reference","center"):
            mask = lost(means[key], means[name])
            row = heatmap(lab.root, name+"-vs-"+key, means[key], means[name])
            row.update(dark=describe(mask), repeated=describe(mask & union),
                       outside_selection=describe(mask & ~union))
            comparisons[key] = row
            Image.fromarray(mask.astype("uint8")*255).save(lab.root/(name+"-vs-"+key+"-dark.png"))
    report["pixels"] = []
    for i,(y,x) in enumerate(np.argwhere(union)):
        col = dict(x=int(x), y=int(y))
        for name in PROBES:
            peaks = data[name][:,i].max(axis=1)
            col[name] = dict(max_channel=peaks.tolist(), mean_rgb=means[name][y,x].tolist(),
                             peak_interval=interval(peaks), above_point_one=int((peaks>.1).sum()))
        report["pixels"].append(col)
    return report


def run(args):
    lab = Lab(args.viewer, args.output, DISPLAY, args.scene.parent)
    lab.env.pop("MGIP_REF_TERMS", None)
    base, config, masks, union = discovery(lab, args.scene, args.discovery)
    lab.env["MGIP_FRONTIER_DENOISER"] = {"MTL4FXTemporalDenoisedScaler":"metalfx",
                                         "REBLUR_DIFFUSE_SPECULAR":"reblur"}[base["denoiser"]]
    save(lab.root/"selection.json", dict(seeds=CONFIRM,discovery=digest(args.discovery/"regions.json"),
         original=config,labels=list(PROBES),regions={k:describe(v) for k,v in masks.items()}))
    sums = {k:np.zeros((*DISPLAY[::-1],3),np.float64) for k in PROBES}
    points = {k:[] for k in PROBES}
    for seed in CONFIRM:
        for name in PROBES:
            image = trace(lab, args.scene, seed, name, base, config)
            sums[name] += image
            points[name].append(image[union])
            print(seed, name, float(image.mean()), flush=True)
    data = {k:np.asarray(v,np.float64) for k,v in points.items()}
    means = {k:v/len(CONFIRM) for k,v in sums.items()}
    report = summarize(lab, masks, union, data, means)
    save(lab.root/"confirmation.json", report)
    for key, row in report["views"].items():
        print(key, {k:(v["dark"]["pixels"],v["repeated"]["pixels"]) for k,v in row.items()})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--scene", type=Path, default=Path("out/sponza/camera.gltf"))
    parser.add_argument("--discovery", type=Path, required=True, help="same build's frontier_dark_regions output")
    run(parser.parse_args())
