"""Regression for pavement and cafe energy across cameras, streams and visibility paths."""
from argparse import ArgumentParser
from pathlib import Path

from frontier_fixtures import save
from frontier_lab import Lab, compare_views, require
from frontier_quality_compare import references, metrics, convergence, digest, load

REGIONS = {"west": ("road_shadow", "road_sun", "road_pools"),
           "paving": ("road", "reflection")}


def run(root, viewer, output, cafe=False):
    scenes = root/"Q03/scene"
    base = root/"Q05/base/metrics.json"
    require(digest(base) == base.with_suffix(".sha256").read_text().strip(), "unfrozen baseline")
    frozen = load(base)
    require(digest(scenes/"inputs.json") == frozen["inputs"], "scene manifest")
    for key, expected in load(scenes/"inputs.json").items():
        require(digest(scenes/key) == expected, key)
    output.mkdir(parents=True, exist_ok=False)
    lab = Lab(viewer, output, (960,540), scenes=scenes)
    report = dict(viewer=digest(viewer), captures={}, failures=[])
    selection = {"west": ("cafe",), "cafe": ("lit_window", "awning")} if cafe else REGIONS
    for name, regions in selection.items():
        (a,b), sources = references(root/"Q04"/name, scenes/(name+".gltf"))
        require(sources == frozen["views"][name]["sources"] and
                convergence(metrics(a,b,name)), "reference changed or too noisy")
        target = .5*(a+b)
        first = None
        for seed in (4111,12345):
            for vb in (0,1):
                for channel in ("RawMean" if cafe else "Noisy","Beauty"):
                    key = f"{name}-{seed}-{vb}-{channel}"
                    image, meta = lab.run(name, key, tvb2=vb, rt_samples=4, rt_bounces=3,
                                          rt_frames=32, rt_seed=seed, rt_view=channel,
                                          rt_motion=0, cycles_lights=1)
                    first = first or meta
                    compare_views(meta, first)
                    require(meta["tvb2_active"] == bool(vb) and meta["channel"] == channel
                            and meta["denoised"] == (channel == "Beauty")
                            and meta["rays_per_lobe"] == 4 and meta["max_bounces"] == 3
                            and meta["rt_frames"] == 32, "unexpected capture")
                    rows = metrics(image, target, name)["regions"]
                    report["captures"][key] = {r: rows[r] for r in regions}
                    for r in regions:
                        if abs(rows[r]["bias"]) > rows[r]["limit"]:
                            report["failures"].append([key, r])
                    save(output/("cafe.json" if cafe else "paving.json"), report)
    require(not report["failures"], str(report["failures"]))


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    for key in ("root","viewer","output"):
        parser.add_argument(key, type=Path)
    parser.add_argument("--cafe",action="store_true")
    run(**vars(parser.parse_args()))
