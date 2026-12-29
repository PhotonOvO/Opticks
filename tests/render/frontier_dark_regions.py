"""Revisit old bright pixels that became dark in the Frontier Noisy channel.

Use the old and current default stream only for selecting regions. Measure
their radiance on eight held-out streams and independent reference paths.
A second PT capture at pixel centers isolates subpixel coverage; the
independent jittered PT remains the reference. The masks, their full-frame
rates and original errors are never adjusted.
"""
import argparse
from pathlib import Path

import numpy as np
from PIL import Image

from frontier_baseline import system_pair
from frontier_fixtures import save
from frontier_lab import Lab, compare_views, heatmap, read, require
from frontier_parity import DISPLAY, LIMITS, PT, SEEDS
from frontier_preview import assets, digest, pixels
from frontier_wavefront import lines


def components(mask):
    """Find four-connected sets. For equal areas keep the top-left one."""
    pending = set(map(tuple, np.argwhere(mask)))
    largest, count = [], 0
    while pending:
        stack, group = [pending.pop()], []
        count += 1
        while stack:
            y, x = stack.pop()
            group.append((y, x))
            for p in ((y-1, x), (y+1, x), (y, x-1), (y, x+1)):
                if p in pending:
                    pending.remove(p)
                    stack.append(p)
        if len(group) > len(largest) or (len(group) == len(largest) and min(group) < min(largest)):
            largest = group
    selected = np.zeros_like(mask)
    if largest:
        y, x = np.asarray(largest).T
        selected[y, x] = True
    return count, selected


def lost(before, after):
    return (before.max(axis=2) > .1) & (after.max(axis=2) < .001)


def interval(samples):
    x = np.array(samples, dtype=np.float64)
    require(len(x) == 8 and np.isfinite(x).all(), "eight independent seeds required")
    half = 2.364624251 * x.std(ddof=1) / np.sqrt(len(x))
    return dict(mean=float(x.mean()), ci95=[float(x.mean()-half), float(x.mean()+half)])


def describe(mask):
    y, x = np.where(mask)
    return dict(pixels=len(x), fraction=float(mask.mean()),
                xyxy=[int(x.min()), int(y.min()), int(x.max()), int(y.max())] if len(x) else None)


def first_hits(lab, scene, config, mask):
    """Keep every suspect pixel, including those found only with subpixel jitter."""
    y,x = np.where(mask)
    data = {}
    base = read(lab.root/str(SEEDS[0])/"inline/image.pfm.json")
    settings = dict(config, pt_sky=.3, rt_seed=SEEDS[0], rt_wavefront=0)
    for view in ("Depth","Normal","Albedo","Roughness","Metallic","Emission","F0"):
        pt,info = lab.run(scene,"hits/pt-"+view,mode=PT,pt_sky=.3,
                          pt_seed=SEEDS[0],pt_samples=1,pt_aov=view)
        compare_views(info,base)
        require(not info.get("pt_diagnostic_terms",0) and info["channel"]==view,
                "unexpected diagnostic on first hit")
        data["pt-"+view] = pt[mask].tolist()
        for vb,tag in ((1,"vb"),(0,"hw")):
            val,info = lab.run(scene,"hits/"+tag+"-"+view,
                               **dict(settings,rt_view=view,tvb2=vb,vb_materials=vb))
            compare_views(info,base,("rt_seed","max_bounces","rt_frames","rt_reuse","rays_per_lobe"))
            data[tag+"-"+view] = val[mask].tolist()
    for view in ("Visibility","DirectDiffuse","DirectSpecular","IndirectDiffuse","IndirectSpecular"):
        val,info = lab.run(scene,"hits/"+view,**dict(settings,rt_view=view))
        compare_views(info,base,("rt_seed","max_bounces","rt_frames","rt_reuse","rays_per_lobe"))
        data[view] = val[mask].tolist()
    # Compare a one-bounce PT (including terminal emitters) to the four-bounce reference.
    lab.env["MGIP_REF_TERMS"] = "16"
    try:
        direct,info = lab.run(scene,"hits/direct-center",mode=PT,pt_sky=.3,
                              pt_seed=SEEDS[0],pt_samples=64,pt_bounces=1)
    finally:
        lab.env.pop("MGIP_REF_TERMS")
    compare_views(info,base)
    require(info.get("pt_diagnostic_terms")==16 and info["spp"]==64 and info["converged"] and info["max_bounces"]==1,
            "missing direct diagnostic")
    data["pt-one-bounce"] = direct[mask].tolist()
    for name in ("inline","reference","pixel-center"):
        data[name]=[pixels(lab.root/str(s)/name/"image.pfm")[mask].tolist() for s in SEEDS]
    return dict(xy=np.stack([x,y],1).tolist(),probes=data,seeds=SEEDS)


def measure(lab, scene, original):
    model = lab.scenes / (scene + ".gltf")
    require(assets(model) == read(original/"inputs.json"), "different scene or environment")
    config = dict(tvb2=1, rt_samples=2, rt_frames=8, rt_bounces=3, rt_motion=1,
                  rt_adaptive=1, rt_view="Noisy", rt_reuse="PT", rt_guiding=1, vb_materials=1)
    require(read(original/"report.json")["inline"]["config"] == dict(config, frontier_mode="HybridRT"),
            "different baseline settings")
    lab.env.pop("MGIP_REF_TERMS", None)
    old_meta = read(original/"inline.pfm.json")
    lab.env["MGIP_FRONTIER_DENOISER"] = dict(REBLUR_DIFFUSE_SPECULAR="reblur",
        MTL4FXTemporalDenoisedScaler="metalfx")[old_meta["denoiser"]]

    def sample(seed, wave):
        tag = f"{seed}/" + ("wave" if wave else "inline")
        hdr, info = lab.run(scene, tag, pt_sky=.3, rt_seed=seed, rt_wavefront=int(wave), **config)
        log = (lab.root/tag/"render.log").read_text()
        counters = lines(log, "FrontierPaths")
        require(info["channel"] == "Noisy" and not info["denoised"] and info["tvb2_active"]
                and info["vb_materials"] and info["rt_reuse"] == 2 and info["rt_guiding"]
                and info["rt_frames"] == 8 and info["rt_adaptive"] and
                all(sum(int(row[k]) for row in counters) > 0 for k in ("visible", "guided_draws")),
                tag + " missing guide or resampling work")
        return hdr, pixels(lab.root/tag/"image.png"), info

    require(0 not in SEEDS and len(set(SEEDS)) == 8, "selection and measurement seeds must be disjoint")
    raw, display, current = sample(0, False)
    replay, replay_png, _ = sample(0, True)
    require(np.array_equal(raw, replay) and np.array_equal(display, replay_png), "selection traversal mismatch")
    # The source JSON and every external asset were checked above. The
    # package may have moved, but the two camera files must still match.
    require(Path(old_meta["scene"]).name == Path(current["scene"]).name == model.name, "different scene")
    system_pair("inline", dict(old_meta, scene=model.name), dict(current, scene=model.name), current["backend"])
    before = pixels(original/"inline.pfm")
    old_png = pixels(original/"inline.png")
    require(np.array_equal(before, pixels(original/"split.pfm")) and
            np.array_equal(old_png, pixels(original/"split.png")), "old traversal mismatch")
    report = dict(reference={p.name:digest(p) for p in
                  (original/"inline.pfm", original/"inline.png", original/"inline.pfm.json", original/"inputs.json")},
                  seeds=SEEDS, regions={}, held_out=[], original={}, config=config)
    masks = {}
    for key, a, b in (("linear", before, raw), ("display", old_png, display)):
        mask = lost(a, b)
        groups, biggest = components(mask)
        masks[key], masks[key + "_largest"] = mask, biggest
        report["original"][key] = dict(**heatmap(lab.root, "delta-" + key, a, b),
            components=groups, reverse=describe(lost(b, a)), exceeds_rate=bool(mask.mean()>LIMITS["lost_bright"]))
    for name, mask in masks.items():
        Image.fromarray(mask.astype("uint8")*255).save(lab.root/(name+".png"))
        report["regions"][name] = describe(mask)
        if np.any(mask):
            report["regions"][name].update(
                old_linear=float(before[mask].mean()), current_linear=float(raw[mask].mean()))
    save(lab.root/"selection.json", report)
    sums = [np.zeros_like(raw, dtype=np.float64) for _ in range(3)]
    persistent = {name:mask.copy() for name,mask in masks.items()}
    for seed in SEEDS:
        noisy, png, meta = sample(seed, False)
        wave, other, _ = sample(seed, True)
        require(np.array_equal(noisy,wave) and np.array_equal(png,other), "inline/wave mismatch")
        settings = dict(mode=PT, pt_sky=.3, pt_seed=seed, pt_samples=64, pt_bounces=4)
        pt, info = lab.run(scene, f"{seed}/reference", **settings)
        lab.env["MGIP_REF_TERMS"] = "16"
        try:
            center, diag = lab.run(scene, f"{seed}/pixel-center", **settings)
        finally:
            lab.env.pop("MGIP_REF_TERMS")
        compare_views(info, meta)
        compare_views(diag, info, ("seed", "spp", "channel", "samples_per_dispatch"))
        require(all(m["converged"] and m["spp"]==64 and not m["denoised"] for m in (info, diag)),
                "reference did not converge")
        require(not info.get("pt_diagnostic_terms",0) and diag.get("pt_diagnostic_terms")==16 and
                not np.array_equal(pt,center), "missing pixel center diagnostic")
        entry = dict(seed=seed, regions={}, dark_vs_pt=describe(lost(pt,noisy)),
                     dark_vs_center=describe(lost(center,noisy)))
        for name, mask in masks.items():
            if not mask.any():
                continue
            still_dark = (noisy if name.startswith("linear") else png).max(axis=2)<.001
            persistent[name] &= still_dark
            entry["regions"][name] = dict(current=float(noisy[mask].mean()), reference=float(pt[mask].mean()),
                                           center=float(center[mask].mean()),
                                           dark=int((still_dark & mask).sum()))
        sums[0] += noisy
        sums[1] += pt
        sums[2] += center
        report["held_out"].append(entry)
        print(seed, entry["dark_vs_pt"]["pixels"], "dark relative to PT", flush=True)
    mean, reference, center = [s / len(SEEDS) for s in sums]
    report["mean_vs_reference"] = dict(**heatmap(lab.root, "mean-vs-pt", mean, reference),
                                        dark=describe(lost(reference,mean)))
    report["mean_vs_center"] = dict(**heatmap(lab.root, "mean-vs-center", mean, center),
                                     dark=describe(lost(center,mean)))
    jitter_dark, center_dark = lost(reference,mean), lost(center,mean)
    coverage = {}
    for key, mask in (("jitter",jitter_dark), ("center",center_dark),
                      ("both",jitter_dark & center_dark), ("jitter_only",jitter_dark & ~center_dark),
                      ("center_only",center_dark & ~jitter_dark)):
        n, biggest = components(mask)
        row = dict(**describe(mask), components=n, largest=describe(biggest))
        if mask.any():
            row.update(current=float(mean[mask].mean()), reference=float(reference[mask].mean()),
                       center=float(center[mask].mean()))
        coverage[key] = row
        Image.fromarray(mask.astype("uint8")*255).save(lab.root/("dark-"+key+".png"))
    report["coverage"] = coverage
    for name, row in report["regions"].items():
        if not row["pixels"]:
            continue
        values = [entry["regions"][name] for entry in report["held_out"]]
        row.update(persistent=describe(persistent[name]),
                   current=interval([v["current"] for v in values]),
                   reference=interval([v["reference"] for v in values]),
                   center=interval([v["center"] for v in values]),
                   delta_center=interval([v["current"]-v["center"] for v in values]),
                   delta=interval([v["current"]-v["reference"] for v in values]))
    save(lab.root/"regions.json",report)
    save(lab.root/"first-hits.json",first_hits(lab,scene,config,jitter_dark | center_dark))
    print("Mean dark pixels", {k:v["pixels"] for k,v in coverage.items()})
    print("Original rates", report["regions"]["linear"]["fraction"], report["regions"]["display"]["fraction"],
          "held-out mean dark vs PT", report["mean_vs_reference"]["dark"]["fraction"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--scene", type=Path, default=Path("out/sponza/camera.gltf"))
    parser.add_argument("--reference", type=Path, required=True, help="original capabilities folder")
    args = parser.parse_args()
    measure(Lab(args.viewer, args.output, DISPLAY, args.scene.parent), args.scene.stem, args.reference)
