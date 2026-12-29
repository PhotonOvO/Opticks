"""Stress shared geometry, image and AS residency through live budget changes."""
import argparse
import os
from pathlib import Path

import numpy as np
from PIL import Image

from frontier_fixtures import camera, save
from frontier_geometry import command
from frontier_lab import Lab, read, require, heatmap
from frontier_lod import Directory, lit_patches


def model(root):
    path = lit_patches(root)
    doc = read(path)
    # Two color textures and one shared linear map. Non-square odd
    # extents detect base-level-only or rounded mip-chain accounting.
    doc.update(images=[], textures=[])
    total = 0
    for i, (w, h) in enumerate(((641, 321), (513, 257), (385, 193))):
        y, x = np.mgrid[:h, :w]
        rgba = np.stack([133+95*np.sin(x*.032+y*.08), 158+87*np.cos(x*.078-y*.014),
                         48+164*((x//47+y//39) % 2), np.full_like(x, 255)], axis=-1)
        if i == 2:
            rgba[..., 0] = 100+26*np.sin(x*.11)
            rgba[..., 1] = 134+20*np.cos(y*.1)
            rgba[..., 2] = 255
        uri = f"test{i}.png"
        Image.fromarray(rgba.astype(np.uint8)).save(root/uri)
        doc["images"].append(dict(uri=uri))
        doc["textures"].append(dict(source=i))
        while True:
            total += w*h*4
            if w == h == 1:
                break
            w, h = max(1, w//2), max(1, h//2)
    for i in range(2):
        m = doc["materials"][i]
        m["pbrMetallicRoughness"]["baseColorTexture"] = dict(index=i)
        m["normalTexture"] = dict(index=2)
    doc["extensions"]["KHR_lights_punctual"]["lights"][0]["intensity"] = 2049
    save(path, doc)
    return path, total


def prepare(viewer, root, extent=(193, 109)):
    os.environ["MGIP_FRONTIER_STREAM_TRACE"] = "1"
    scene, mips = model(root/"fixtures")
    lab = Lab(viewer, root, extent, scene.parent)
    pair = root/"test.fscene", root/"test.fvg"
    stats = command(lab.viewer, scene, "--build-geometry", pair[1], "--scene-data", pair[0])
    return lab, pair, Directory(pair[1]), dict(archive=stats, mips=mips)


def config(pair):
    return dict(geometry=pair, geometry_cut="stream", tvb2=1, vg_lod_px=6, frustum=1, occlusion=1,
                atlas=1, vt_stream=1, vt_storage="Atlas", pt_sky=.3, rt_frames=1, rt_samples=1,
                rt_bounces=3, rt_view="Albedo", rt_cache=1, rt_cache_slots=32768, rt_denoise=0,
                rt_wavefront=1, rt_reuse="PT", rt_guiding=1)


MIB = 1 << 20


def audit(info, layout, mips):
    s, v = info["stream"], info["vt"]
    m, q, r = info["memory"], info["residency"], s["rt"]
    layout.coverage(s)
    require(r["pages"] == s["pages"] and r["version"] == s["version"] and r["tlas"]
            and not (r["failures"] or s["failed"] or s["admission"]["conflicts"]),
            "torn mapping, failed build or pinned eviction")
    groups, total = m["groups"], m["tracked"]
    for key in ("requested", "physical", "count", "retiring"):
        require(sum(g[key] for g in groups.values()) == total[key], f"native {key} accounting")
    require(not m["failures"] and m["allocations"]-m["releases"] == total["count"]
            and total["physical"] <= total["peak"] and m["device_peak"] >= m["device"] > 0,
            "allocation observer or driver sample unavailable")
    require(all(g["retiring"] <= g["physical"] <= g["peak"] for g in groups.values()), "allocation peak")
    require(groups["geometry"]["count"] == 1 and groups["geometry"]["requested"] == s["arena"]
            and s["bytes"] == q["geometry"]["resident"] <= s["arena"] <= groups["geometry"]["physical"],
            "arena double counted or overrun")
    require(q["geometry"]["logical"] == sum(((p[9]*48+p[10]*4+47)//48)*48 for p in layout.pages),
            "incomplete geometry size")
    require(r["blas_bytes"] == q["blas"]["resident"] and r["pinned"] == q["blas"]["pinned"]
            and r["tlas_bytes"] <= groups["tlas"]["requested"] and groups["scratch"]["physical"] > 0,
            "missing acceleration structures or scratch")
    require(groups["blas"]["requested"] == r["blas_bytes"]+q["transition"], "compaction overlap")
    require(q["texture"]["logical"] == mips == v["logical"], "missing mip levels")
    require(v["active_slots"] == sum(sum(i != 0xffffffff for i in row) for row in v["mapped"]),
            "duplicated physical tail slot")
    slot = v["pitch"]**2*4
    fixed = v["direct"]+v["tables"]
    require(q["texture"]["resident"] == fixed+v["active_slots"]*slot and
            q["texture"]["pinned"] == fixed+sum(a["tails"] for a in v["atlases"])*slot and
            q["texture"]["resident"] <= v["allocated"] <= groups["texture"]["physical"],
            "virtual range counted as physical storage")
    for name in ("history", "queue", "signals", "traversal", "feedback", "scene_tables", "uploads"):
        require(groups[name]["physical"] > 0, "unmeasured "+name)
    require(q["fixed"] == sum(cost["physical"] for key, cost in groups.items()
                              if key not in ("geometry", "texture", "blas", "other")), "missing fixed cost")
    require(q["floor"] == q["fixed"]+q["pinned"] and q["pinned"] == sum(q[k]["pinned"]
            for k in ("geometry", "texture", "blas")), "minimum accounting")
    require(q["mapped"] == sum(q[k]["resident"] for k in ("geometry", "texture", "blas")) and
            q["charged"] == q["mapped"]+q["fixed"]+q["transition"] <= q["peak"],
            "version or temporary counted twice")
    return dict(actual=total["physical"], device=m["device"], logical=q["charged"],
                status=q["status"], geometry=s["bytes"], triangles=s["triangles"],
                pages=s["selected"], vt=v["active_slots"], tex_bytes=q["texture"]["resident"],
                denied=s["admission"]["last_denied"], pending=s["pending"], tlas=r["serial"],
                vt_misses=v["last_misses"], vt_pressure=v["last_pressure"],
                geometry_evictions=s["admission"]["reclaimed"], as_evictions=r["evicted"],
                vt_evictions=v["evictions"], builds=r["builds"], copies=s["copies"],
                uploads=v["uploads"], blas=r["blas_bytes"], as_physical=groups["blas"]["physical"])


def stable(frames, begin, end):
    rows = frames[begin:end]
    require(all(x["status"] == rows[0]["status"] and not x["pending"] for x in rows),
            f"not drained {begin}:{end}")
    for key in ("geometry", "vt", "pages", "tlas", "vt_evictions", "uploads", "builds", "copies",
                "as_evictions", "geometry_evictions"):
        require(len({x[key] for x in rows}) == 1, f"churn {begin}:{end} {key}")
    return rows[-1]


def run(viewer, root, sparse):
    lab, pair, layout, report = prepare(viewer, root)
    here = dict(camera=camera((0, 0, 6)))
    options = config(pair)
    # Probe the backend's non-streamable cost first. Only the absolute
    # driver-dependent floor varies. The competing payload gets 1.5 MiB.
    probe = lab.run("terrain", "probe", sequence=[here]*36, **options)
    q = probe[-1][1]["residency"]
    low = (q["reserve"]+q["pinned"])/MIB + 1.5
    high = max(128., low+32.)
    report.update(high=high, pressure=low, below=.25, runs={})
    seq = [dict(here, vg_resident_mb=limit) for limit, count in
           [(high, 40), (low, 96), (.25, 40), (high, 64)] for _ in range(count)]
    # Below the hard geometry reservation even the proxy cannot be installed.
    failure = command(lab.viewer, pair[0], "--geometry", pair[1], "--geometry-cut", "stream",
                      "--scene-camera", "--extent", "193x109", "--output", root/"invalid.png",
                      "pipeline=Frontier", "frontier_mode=DiagnosticRaster", "vg_geometry_mb=.01",
                      failure="Geometry arena below pinned root cost")
    report["hard_floor"] = failure

    # The first deformation can arrive after all spare space has been
    # consumed by static detail. Set aside the whole mesh before pinning.
    deform = dict(here, deformations=[dict(node=1, stretch=[1.16, 1, 1])])
    leaves = {i for i in layout.leaves if layout.pages[i][3] == 0}
    minimum = sum(((p[9]*48+p[10]*4+47)//48)*48 for p in
                  (layout.pages[i] for i in set(layout.roots) | leaves))
    save(root/"deform.json", [deform])
    report["pose_floor"] = command(
        lab.viewer, pair[0], "--geometry", pair[1], "--geometry-cut", "stream", "--scene-camera",
        "--extent", "193x109", "--sequence", root/"deform.json", "--output", root/"tiny.png",
        "pipeline=Frontier", "frontier_mode=DiagnosticRaster", "vg_geometry_mb=.5",
        failure=f"Geometry arena below pinned deformation cost: need {minimum} bytes")
    moved = lab.run("terrain", "pose", sequence=[here]*26+[deform]+[here]*48,
                    vg_geometry_mb=.63, vg_resident_mb=high, **options)
    pose_rows = [audit(meta, layout, report["mips"]) for _, meta in moved]
    first, last = moved[25][1]["stream"], moved[-1][1]["stream"]
    require(first["bytes"] > minimum and last["admission"]["pinned"] == minimum and
            last["admission"]["reclaimed"] > first["admission"]["reclaimed"] and
            last["promotions"] == last["settles"] == 1 and last["rt"]["blas_refits"] == len(leaves),
            "missed promotion under pressure")
    for _, meta in moved[26:]:
        require(leaves.issubset(meta["stream"]["pages"]), "lost dynamic page under pressure")
    report["pose"] = dict(minimum=minimum, recovered=stable(pose_rows, 54, 75),
                          refits=last["rt"]["blas_refits"], triangles=layout.detail(last["pages"], 0))

    def test(name, **extras):
        frames = lab.run("terrain", name, sequence=seq, **(options | extras))
        out = report["runs"][name] = dict(rows=[], errors={})
        for i, (x, m) in enumerate(frames):
            require(x.std() > .01 and m["residency"]["frames"] == i+1 and
                    m["residency"]["budget"] == int(np.float32(seq[i]["vg_resident_mb"])*MIB),
                    f"budget or output at {i}")
            out["rows"].append(audit(m, layout, report["mips"]))
        rows = out["rows"]
        original, limited, floor, recovered = [stable(rows, i, j)
            for i, j in ((30, 40), (72, 136), (156, 176), (219, 240))]
        out.update(native=frames[-1][1]["memory"], final=frames[-1][1]["residency"],
                   excess=frames[135][1]["residency"], minimum=frames[175][1]["residency"])
        save(root/"joint.json", report)
        require(original["status"] == recovered["status"] == limited["status"] == "within" and
                limited["logical"] <= low*MIB and limited["denied"] > 0 and limited["vt_pressure"] > 0,
                "budget ignored or demand below pressure threshold")
        require(floor["status"] == "below_floor" and floor["pages"] == len(layout.roots)
                and floor["vt"] == 3 and floor["logical"] == out["minimum"]["floor"]
                and out["minimum"]["deficit"] == floor["logical"]-MIB//4 and
                "[FrontierResidency] below_floor" in (root/name/"render.log").read_text(),
                "missing below-floor diagnosis or invalid minimum")
        for key in ("geometry", "as_physical", "vt", "pages"):
            require(floor[key] < limited[key] < original[key], f"no graded reduction of {key}")
        for key in ("as_evictions", "vt_evictions", "geometry_evictions"):
            require(floor[key] > original[key], f"no physical reclamation {key}")
        require(recovered["builds"] > floor["builds"] and recovered["copies"] > floor["copies"] and
                recovered["uploads"] > floor["uploads"] and recovered["pages"] == original["pages"] and
                recovered["vt_misses"] == 0, "recovery bypassed page requests")
        for i in (135, 175, 239):
            out["errors"][str(i)] = heatmap(root, f"{name}-{i}", frames[i][0], frames[39][0])
        require(np.array_equal(frames[-1][0], frames[39][0]), name+" did not recover matching pixels")
        require(recovered["actual"] <= original["actual"] + MIB, "resident bytes grew across recovery")
        # Includes the overlapping compacted/uncompacted AS, all observed
        # non-streaming buffers and heap alignment, excludes driver internals.
        ceiling = (96 if frames[0][1]["backend"] == "metal" else 256)*MIB
        require(out["native"]["tracked"]["peak"] <= ceiling and
                out["final"]["max_transition"] > 0, "allocation peak or build overlap")
        out["peak_limit"] = ceiling
        save(root/"joint.json", report)
        print(name, "MiB", [round(r["logical"]/MIB, 3) for r in (original, limited, floor, recovered)],
              "peak", out["native"]["tracked"]["peak"], flush=True)

    test("atlas")
    test("bounded", vg_geometry_mb=.83, vt_mb=1.6)
    if sparse:
        test("sparse", vt_storage="Sparse")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("root", type=Path)
    parser.add_argument("--sparse", action="store_true")
    a = parser.parse_args()
    run(a.viewer, a.root, a.sparse)
