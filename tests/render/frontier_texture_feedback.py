"""T02. Actual GPU texture feedback, offscreen secondary rays and physical page recycling."""
import argparse
import os
from pathlib import Path

import numpy as np

from frontier_fixtures import camera
from frontier_lab import Lab, compare_views, heatmap, read, require, save
from frontier_virtual import fixture


def mirror(root):
    # The textured emissive panel is behind the pinhole, out of *every*
    # primary frustum. The only camera-facing triangle pair is untextured.
    path = fixture(root, "mirror", w=769, h=385, repeat=1)
    doc = read(path)
    doc["nodes"][1].update(translation=[0, 0, 4], scale=[22, 11, 1])
    doc["materials"][0]["doubleSided"] = True
    doc["materials"][0]["pbrMetallicRoughness"]["baseColorFactor"] = [0, 0, 0, 1]
    doc["materials"].append(dict(pbrMetallicRoughness=dict(
        baseColorFactor=[.96, .96, .96, 1], metallicFactor=1., roughnessFactor=0)))
    doc["meshes"].append(dict(primitives=[dict(doc["meshes"][0]["primitives"][0], material=1)]))
    doc["nodes"].append(dict(name="mirror", mesh=1, scale=[10, 8, 1]))
    doc["scenes"][0]["nodes"].append(2)
    save(path, doc)
    # Also isolate actual mirror hits from explicit emissive-light sampling.
    panel = doc["materials"][0]
    panel["pbrMetallicRoughness"].update(baseColorFactor=[1, 1, 1, 1], metallicFactor=.03)
    panel["emissiveFactor"] = [0, 0, 0]
    key = "KHR_lights_punctual"
    doc.update(extensionsUsed=[key], extensions={key: dict(lights=[
        dict(type="point", intensity=35, range=20)])})
    doc["nodes"].append(dict(name="light", translation=[0, 1, 1.5], extensions={key: dict(light=0)}))
    doc["scenes"][0]["nodes"].append(3)
    save(root/"mirror-lit.gltf", doc)


def pose(x, frames=24):
    return [dict(camera=camera([x, 0, 1.24], [x, 0, 0])) for _ in range(frames)]


def controls(kind, view="Albedo"):
    if kind == "pt":
        return "PathTracing", dict(pt_aov=view, pt_samples=1)
    if kind == "hybrid":
        return "HybridRT", dict(rt_view=view, rt_denoise=0, rt_frames=1, rt_samples=1)
    return "DiagnosticRaster", dict(tvb2=int(kind == "vb"), debug_view=view, occlusion=1)


def occupied(v):
    return [set(rows[p["tails"]:]) - {0xffffffff} for rows, p in zip(v["mapped"], v["atlases"], strict=True)]


def check_storage(v, storage):
    require(v["path"] == storage.lower(), "storage fallback " + storage)
    require(0 < v["allocated"] <= v["budget"] < v["logical"], "not overcommitted")
    require(v["allocated"] == v["tables"] + v["direct"] + sum(p["bytes"] for p in v["atlases"]),
            "physical budget")
    require(v["transfer_bytes"] == v["uploads"]*v["pitch"]**2*4, "whole texture transferred")
    if storage == "Sparse":
        require(v["maps"] == v["uploads"] and v["unmaps"] == v["evictions"], "no placement updates")
        for p in v["atlases"]:
            require(p["virtual_bytes"] > p["bytes"] == 16384*p["slots"], "sparse heap size")
            require(p["initial_bytes"] == p["tails"]*16384, "staging contains unmapped data")
    else:
        require(v["maps"] == v["unmaps"] == 0 and v["pitch"] == 66, "unexpected placement")
    live = occupied(v)
    require(not live[0] & live[1], "format pools share pages")
    require(len(live[0] | live[1]) == v["uploads"] - v["evictions"] == v["resident"] - v["pinned"],
            "aliased or lost page")


def priority(v):
    # Recompute the expected ranking from the histogram and the *previous*
    # mapping. Hits have a 12.5% preference over an equally popular newcomer.
    def rank(row):
        page, _, primary, secondary, resident = row
        return not primary, -(primary*2+secondary)*(8+resident), page
    ranked = sorted(v["priorities"], key=rank)
    require(v["priorities"] == ranked, "incorrect weighted ordering")
    chosen = []
    for k, p in enumerate(v["atlases"]):
        chosen.append({a[0] for a in [r for r in ranked if r[1] == k][:p["slots"]-p["tails"]]})
    require(set(v["added"]) <= (chosen[0] | chosen[1]), "uploaded a lower priority page")
    require(not set(v["removed"]) & (chosen[0] | chosen[1]), "evicted a requested winner")
    require(len(ranked) - sum(map(len, chosen)) == v["last_pressure"], "missing pressure")
    return chosen


def feedback(lab, storage, report):
    for kind in ("vb", "hw", "pt", "hybrid"):
        tag = storage + "-" + kind
        mode, options = controls(kind)
        seq = pose(-2) + pose(2) + pose(-2)
        samples = lab.run("surface", tag, mode, sequence=seq, pt_sky=0, vt_stream=1,
                          vt_mb=2.3, vt_storage=storage, **options)
        stats = [m["vt"] for a, m in samples]
        for v in stats:
            check_storage(v, storage)
            priority(v)
        final = stats[-1]
        require(final["rays"] == 0, tag+" secondary hits on an isolated plane")
        require(final["requests"] >= final["uploads"] > final["evictions"] > 0 and
                final["revisits"] > 0 and final["screen"] > 0, tag+" no working-set change")
        for end in (24, 48, 72):
            require(all(v["last_screen"] > 0 and v["last_misses"] == 0 and not v["added"]
                        for v in stats[end-8:end]), tag+" failed to settle")
        report[tag] = {key: final[key] for key in ("requests", "screen", "rays", "hits", "misses",
            "uploads", "evictions", "revisits", "maps", "unmaps", "allocated")}
        print(tag, report[tag], flush=True)
        save(lab.root/"feedback.json", report)

    # Oversubscribe even one view. It should keep the best set, not cycle
    # continuously through invisible or low-importance pages.
    tag = storage+"-pressure"
    frames = lab.run("surface", tag, "DiagnosticRaster", sequence=pose(-2, 36), tvb2=1,
                     debug_view="Albedo", vt_stream=1, vt_mb=.8, vt_storage=storage)
    for _, info in frames[-12:]:
        v = info["vt"]
        check_storage(v, storage)
        require(v["last_pressure"] > 0 and priority(v) == occupied(v), "pressure priority")
        require(not v["added"] and not v["removed"], "steady-state churn")
    report[tag] = dict(uploads=v["uploads"], pressure=v["last_pressure"], hits=v["last_hits"])
    print(tag, report[tag], flush=True)


def reflections(lab, storage, report, scene):
    seq = [dict(camera=camera([0, 0, 2]))]*24
    for mode in ("PathTracing", "HybridRT"):
        tag = storage+"-"+scene+"-"+mode
        pt = mode == "PathTracing"
        options = (dict(pt_samples=7, pt_block=2, pt_bounces=2) if pt else
                   dict(rt_samples=1, rt_bounces=2, rt_view="IndirectSpecular", rt_frames=1, rt_denoise=0))
        outputs, reference = [lab.run(scene, tag+suffix, mode, sequence=seq, pt_sky=0,
                                     vt_stream=1, vt_mb=mb, vt_storage=storage, **options)
                              for suffix, mb in [("", 4), ("-full", 0)]]
        diff = []
        ray_pages = set()
        for (a, m), (b, n) in zip(outputs, reference, strict=True):
            v = m["vt"]
            check_storage(v, storage)
            compare_views(m, n)
            require(n["vt"]["resident"] == n["vt"]["pages"], tag+" incomplete reference")
            require(v["screen"] == 0 and not v["screen_ids"], tag+" mirror test has a primary request")
            ray_pages.update(v["ray_ids"])
            require(set(v["added"]) <= ray_pages, tag+" unrelated upload")
            if pt:
                require(m["converged"] and m["spp"] == 7, "mixed or unfinished PT estimate")
            diff.append(float(np.mean(np.abs(a-b))))
        require(v["rays"] > 0 and v["uploads"] > 0 and v["last_misses"] == 0, tag+" no secondary response")
        require(diff[0] > (.02 if pt else .0005) and max(diff[-10:]) < .00005, tag+" reflection "+str(diff))
        require(max(diff[-10:]) < diff[0]*.01, tag+" failed to restore detail")
        heatmap(lab.root, tag+"-initial", outputs[0][0], reference[0][0], 8 if pt else 150)
        heatmap(lab.root, tag+"-settled", outputs[-1][0], reference[-1][0], 8 if pt else 150)
        report[tag] = dict(primary=v["screen"], ray_pages=len(ray_pages), taps=v["rays"],
                           uploads=v["uploads"], first=diff[0], steady=max(diff[-10:]), series=diff)
        print(tag, len(ray_pages), v["uploads"], diff[0], max(diff[-10:]), flush=True)
        save(lab.root/"feedback.json", report)


def run(viewer, root, sparse):
    os.environ["MGIP_FRONTIER_STREAM_TRACE"] = "1"
    path = fixture(root/"assets", w=1025, h=513, repeat=1)
    mirror(path.parent)
    lab = Lab(viewer, root, (193, 109), path.parent)
    probe = lab.run("surface", "probe", "DiagnosticRaster", sequence=pose(-2, 3),
                    vt_stream=1, vt_mb=2.3, tvb2=1)
    automatic = probe[-1][1]["vt"]["path"]
    if sparse:
        require(automatic == "sparse", "hardware placement was not selected")
    report = dict(automatic=automatic)
    for storage in (["Atlas", "Sparse"] if automatic == "sparse" else ["Atlas"]):
        feedback(lab, storage, report)
        for scene in ("mirror-lit", "mirror"):
            reflections(lab, storage, report, scene)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("viewer", type=Path)
    cli.add_argument("root", type=Path)
    cli.add_argument("--sparse", action="store_true", help="Require hardware placement in addition to atlas")
    run(**vars(cli.parse_args()))
