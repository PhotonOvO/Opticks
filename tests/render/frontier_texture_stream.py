"""T03. Continuous A to B to A image quality, silhouette, shadow and residency audit."""
import argparse
import os
from pathlib import Path

import numpy as np

from frontier_lab import Lab, heatmap, require, save
from frontier_texture_feedback import check_storage, controls, fixture, occupied, pose, priority


def path():
    sequence = []
    stops = []
    for x in (-2, 2, -2):
        if sequence:
            for p in np.linspace(-x, x, 9)[1:-1]:
                sequence += pose(float(p), 1)
        i = len(sequence)
        sequence += pose(x, 28)
        stops.append((i, len(sequence)))
    return sequence, stops


def seams(shape, p, tile):
    # Project the original quad into the camera. Include seams of both
    # trilinear levels as well as the repeat boundary, independent of residency.
    height, width = shape[:2]
    x, _, z = p["camera"][12:15]
    y, u = np.mgrid[:height, :width]+.5
    unit = 2*z*np.tan(np.pi/8)/height
    uv = np.stack([(x+(u-width/2)*unit)/(4*1025/513), (y-height/2)*unit/4], axis=-1)+.5-.24
    inside = np.zeros((height, width), dtype=bool)
    for size in ([1025, 513], [512, 256]):
        f = (uv % 1)*size
        d = f % tile
        inside |= ((d < 1.25) | (d > tile-1.25) | (f > np.array(size)-1.25)).any(axis=-1)
    require(int(inside.sum()) >= 1000, "seam test missed the tile boundaries")
    return inside


def sharp(a):
    return sum(float(np.abs(np.diff(a, axis=i)).mean()) for i in (0, 1))


def series(a):
    return {k: a[k] for k in ("frame", "feedback", "version", "requests", "hits", "misses",
        "screen_misses", "ray_misses", "fine_misses", "fine_hits", "last_fine_misses", "last_fine_hits",
        "ray_floor", "feedback_floor", "last_misses", "last_pressure", "uploads", "evictions",
        "revisits", "resident", "allocated", "transfer_bytes", "table_updates", "maps", "unmaps")}


def audit_pages(info, storage):
    last = None
    initial = None
    for m in info:
        v = m["vt"]
        check_storage(v, storage)
        priority(v)
        if last is not None:
            old, new = map(lambda q: set().union(*occupied(q)), (last, v))
            require(new-old == set(v["added"]) and old-new == set(v["removed"]), "unreported page change")
            require(v["frame"] > last["frame"] and v["feedback"] < v["frame"], "feedback ordering")
            require(v["feedback"] >= last["feedback"] and v["allocated"] == last["allocated"], "new allocation")
            require(v["uploads"]-last["uploads"] == len(new-old) <= 32, "whole image transfer")
            require(v["evictions"]-last["evictions"] == len(old-new), "incorrect replacement count")
            require(v["table_updates"]-last["table_updates"] <= (len(new-old)+len(old-new))*256,
                    "whole table rewrite")
        metrics = m["mesh_copies"], m["mesh_upload_bytes"]
        if initial is None:
            initial = metrics
        require(m["scene_uploads"] == 1 and metrics == initial, "scene was re-uploaded")
        last = v
    require(last["revisits"] > 0 and last["evictions"] > 0 and last["requests"] >= last["uploads"] > 0,
            "not testing a working set larger than the pool")
    if not any(m["vt"]["feedback_floor"] for m in info):
        require(last["fine_hits"] == last["hits"] and last["fine_misses"] == last["misses"],
                "unreported feedback change")
    require(last["hits"] > last["misses"] > 0 and last["resident"] < last["pages"], "missing hit accounting")


def lighting_pairs(lab, storage, report):
    # Keep the fully lit variant in addition to primary/alpha coverage.
    # The random emitter competes with reflection textures even when
    # the camera is still. Preserve errors before denoising and clamping.
    sequence = pose(-2)+pose(2)+pose(-2)
    for view, limit in (("Noisy", .01), ("DirectDiffuse", .0085), ("IndirectDiffuse", .0035)):
        key = storage+"-"+view
        images, full = [lab.run("mask", key+suffix, sequence=sequence, pt_sky=0, atlas=1, vt_stream=1,
                                vt_storage=storage, vt_mb=mb, rt_frames=1, rt_samples=1, rt_denoise=0,
                                rt_view=view) for suffix, mb in (("", 2.3), ("-full", 0))]
        audit_pages([m for _, m in images], storage)
        values = []
        for (x, m), (y, n) in zip(images, full, strict=True):
            require(n["vt"]["resident"] == n["vt"]["pages"], "incomplete HDR reference")
            values.append(dict(**series(m["vt"]), mae=float(np.abs(x-y).mean()),
                               signal=float(y.mean()), absolute_peak=float(np.abs(x-y).max())))
        errors = []
        for j, end in enumerate((24, 48, 72)):
            hold = values[end-10:end]
            require(max(r["screen_misses"] for r in hold) == 0, key+" missing primary")
            require(min(r["signal"] for r in hold) > .0005, key+" missing radiance")
            errors.append(float(np.mean([r["mae"] for r in hold])))
            require(errors[-1] < limit, f"{key} HDR MAE {errors[-1]} >= {limit}")
            heatmap(lab.root, key+f"-{j}", images[end-1][0], full[end-1][0], 4)
        report[key] = dict(samples=values, steady=errors, limit=limit)
        save(lab.root/"texture-lighting.json", report)
        print(key, errors, flush=True)


def run(viewer, root, sparse, lighting):
    os.environ["MGIP_FRONTIER_STREAM_TRACE"] = "1"
    assets = root/"assets"
    fixture(assets, w=1025, h=513, repeat=1)
    fixture(assets, "mask", True, w=1025, h=513, repeat=1)
    lab = Lab(viewer, root, (193, 109), assets)
    seq, stops = path()
    report = dict(frames=len(seq), stops=stops, runs={})
    for storage in (["Atlas", "Sparse"] if sparse else ["Atlas"]):
        if lighting:
            lighting_pairs(lab, storage, report["runs"])
            continue
        receivers = []
        for kind, view, masked in [
                ("vb", "Albedo", False), ("hw", "Albedo", False), ("pt", "Albedo", False),
                ("hybrid", "Albedo", False), ("pt", "Normal", False), ("vb", "Normal", False),
                ("pt", "Depth", True), ("hybrid", "Depth", True), ("vb", "Shaded", True),
                ("hw", "Shaded", True)]:
            scene = "mask" if masked else "surface"
            mode, config = controls(kind, view)
            key = f"{storage}-{kind}-{view}"
            opts = dict(pt_sky=0, atlas=1, vt_stream=1, vt_storage=storage, **config)
            actual, full = [lab.run(scene, key+suffix, mode, sequence=seq, vt_mb=mb, **opts)
                            for suffix, mb in [("", 2.3), ("-full", 0)]]
            require(all(m["vt"]["resident"] == m["vt"]["pages"] for _, m in full), "bad reference")
            info = [m for _, m in actual]
            audit_pages(info, storage)
            metrics = [series(m["vt"]) for m in info]
            v = info[-1]["vt"]
            if masked:
                require(v["masks"] == v["packed_masks"] == 1 and
                        0 < v["mask_bytes"] < 1025*513 and v["tables"] > v["mask_bytes"], "coverage budget")
            if view == "Shaded":
                unlit = lab.run(scene, key+"-no-shadow", mode, sequence=seq, vt_mb=0, shadow=0, **opts)
                require(all(m["compute_atlas"] == (kind == "vb") for m in info), "incorrect atlas path")
            err = []
            for i, ((a, m), (b, n)) in enumerate(zip(actual, full, strict=True)):
                e = np.abs(a-b)
                err.append(float(e.mean()))
                row = metrics[i]
                row["mae"] = err[-1]
                row["peak"] = float(e.max())
                if view == "Depth":
                    def back(d):
                        return d[..., 0] > 1.5
                    if kind == "pt":
                        receivers.append(back(b))
                    row["wrong_surface"] = float(np.mean(back(a) != back(b)))
                    require(.25 < np.mean(back(b)) < .75, key+" no alpha coverage")
                    require(row["wrong_surface"] == 0 and row["peak"] == 0, f"{key} incorrect coverage {i}")
                if view == "Shaded":
                    # Mask out the visible front cloth. The region behind
                    # it must match even while its RGB is still streaming.
                    receiver = receivers[i]
                    cast = receiver & ((unlit[i][0]-b).max(axis=-1) > .01)
                    row["shadow_samples"] = int(cast.sum())
                    require(row["shadow_samples"] > 100, key+" no cast shadow on receiver")
                    row["shadow_leak"] = float((a-b)[cast].max())
                    row["receiver_error"] = float(e[receiver].mean())
                    require(row["shadow_leak"] <= 1/255+.000001 and row["receiver_error"] < .0001,
                            f"{key} alpha shadow leaked at {i}")
            results = []
            for j, (lo, hi) in enumerate(stops):
                # Count the entire miss tail, including delayed feedback.
                def quiet(i, all_hits):
                    row = metrics[i]
                    if all_hits and (row["last_misses"] or info[i]["vt"]["added"]):
                        return False
                    return not row["screen_misses"] and row["feedback"] > 0 and row["mae"] <= .0001
                def convergence(all_hits):
                    unsettled = [i for i in range(lo, hi) if not quiet(i, all_hits)]
                    return 0 if not unsettled else 1+max(unsettled)-lo
                primary, total = convergence(False), convergence(True)
                # The emissive cutout also acts as a finite area light.
                # Its random NEE rays can demand more pages than a single
                # view holds. Keep the pressure and raw misses in the log.
                pressure = masked and kind == "hybrid"
                require(primary <= 18 and total <= 18, f"{key} failed to settle {primary}/{total}")
                if pressure:
                    require(any(r["feedback_floor"] and r["last_fine_misses"] > r["last_misses"]
                                for r in metrics[lo:hi]), "no useful ancestor requests")
                    require(any(r["last_pressure"] for r in metrics[lo:hi]), "expected competing NEE samples")
                a, b = actual[hi-1][0], full[hi-1][0]
                region = seams(a.shape, seq[hi-1], v["tile"])
                seam = float(np.abs(a-b)[region].mean())
                detail = sharp(a)/max(1e-12, sharp(b))
                flicker = max(float(np.max(np.abs((actual[i][0]-actual[i-1][0]) -
                                                   (full[i][0]-full[i-1][0])))) for i in range(hi-9, hi))
                require(seam < .0002 and .995 < detail < 1.005, f"{key} seam or blur {seam}, {detail}")
                require(max(err[hi-10:hi]) <= .0001 and max(r["peak"] for r in metrics[hi-10:hi]) < .02,
                        key+" persistent image error")
                require(flicker == 0, key+" flicker after settling")
                delta = heatmap(root, key+f"-{j}", a, b)
                results.append(dict(primary=primary, all_hits=total,
                                    seam=seam, detail=detail, flicker=flicker, delta=delta))
            require(float(np.abs(actual[stops[0][1]-1][0]-actual[-1][0]).mean()) <= .0001, "return visit mismatch")
            if not masked:
                require(err[0] > .01, key+" cold start not exercised")
            report["runs"][key] = dict(stops=results, samples=metrics, mask_bytes=v["mask_bytes"],
                slots=v["atlases"], logical=v["logical"], tables=v["tables"], pinned=v["pinned"])
            save(root/"texture-stream.json", report)
            print(key, [r["all_hits"] for r in results], v["uploads"], v["evictions"], v["revisits"],
                  max(r["seam"] for r in results), max(err[-10:]), flush=True)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("viewer", type=Path)
    cli.add_argument("root", type=Path)
    cli.add_argument("--sparse", action="store_true", help="Also test hardware sparse placement")
    cli.add_argument("--lighting", action="store_true", help="Audit direct, indirect and unfiltered radiance")
    run(**vars(cli.parse_args()))
