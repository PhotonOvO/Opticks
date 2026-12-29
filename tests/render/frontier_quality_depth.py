"""Measure Cornell bounce increments and test independent PT isolation."""
import json
from pathlib import Path
import sys

import numpy as np

from frontier_fixtures import save
from frontier_lab import Lab, require
from frontier_quality_suite import digest, read


def luminance(rgb):
    return float(np.mean(rgb @ [.2126, .7152, .0722]))


def run(root, viewer, output):
    output.mkdir(parents=True, exist_ok=False)
    scenes = root/"F01/scenes/cornell"
    lab = Lab(viewer, output, (160, 90), scenes=scenes)
    report = dict(cycles=[], pt=[], isolation=[])
    for depth in range(5):
        refs = []
        for seed in (4111, 12345):
            p = root/"P05/depth-cycles"/str(depth)/f"cycles-{seed}.exr"
            config = json.loads(p.with_suffix(".json").read_text())
            require(config["sha256"] == digest(scenes/"cornell.gltf") and
                    config["exr_sha256"] == digest(p) and config["seed"] == seed and
                    config["bounces"] == depth and config["samples"] == 1024 and
                    not config["adaptive"] and not config["denoised"], "wrong depth reference")
            refs.append(luminance(read(p)))
        report["cycles"].append(float(np.mean(refs)))

    def capture(name, depth, seed, **opts):
        rgb, info = lab.run("cornell", name, mode="PathTracing", pt_seed=seed,
                            pt_bounces=depth, pt_samples=256, cycles_lights=1, **opts)
        require(info["max_bounces"] == depth and info["spp"] == 256 and
                not info["denoised"] and info["rt_frames"] == 0 and
                info["denoiser"] == "none" and luminance(rgb)>0, "PT budget or pipeline")
        return rgb

    for depth in range(1, 5):
        a, b = [capture(f"depth-{depth}-{seed}", depth, seed) for seed in (31, 103)]
        require(not np.array_equal(a,b), "PT ignored independent seed")
        report["pt"].append(luminance(.5*(a+b)))
        save(output/"study.json", report)
        altered = capture(f"hybrid-{depth}", depth, 31, rt_reuse="PT", rt_cache=1,
                          rt_light_tree=1, rt_guiding=1, rt_adaptive=1, rt_seed=458,
                          rt_denoise=0, rt_bounces=2, rt_samples=1)
        report["isolation"].append(float(abs(a-altered).max()))
        save(output/"study.json", report)
        require(np.array_equal(a, altered), "Hybrid controls affected reference paths")
    print(report)
    require(abs(report["pt"][-1]/report["cycles"][-1]-1)<=.05, "Cornell brightness")


if __name__ == "__main__":
    run(*map(Path, sys.argv[1:]))
