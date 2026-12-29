"""Regression for glossy next-event estimation against actual BSDF hits."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import camera, save
from frontier_lab import Lab, require


def measure(scenes, viewer, output):
    lab = Lab(viewer, output, size=(160, 90), scenes=scenes)
    estimates = []
    for seed in (173, 893):
        frames = lab.run("mesh-clear", str(seed), sequence=[dict(camera=camera((0,0,6)))]*32,
                         rt_seed=seed, rt_samples=4, rt_frames=1, rt_bounces=3, rt_motion=0,
                         rt_view="DirectSpecular", cycles_lights=1)
        require(len(frames) == 32 and all(info["channel"] == "DirectSpecular" and
                info["rays_per_lobe"] == 4 and info["restir"] and not info["denoised"]
                for _, info in frames), "wrong estimator")
        estimates.extend(im[16:74,24:136].mean(axis=2) for im, _ in frames)
    images = np.array(estimates, dtype=float)
    require(images.min() >= 0 and images.mean() > 0, "missing area reflection")
    return dict(mean=float(images.mean()), deviation=float(images.var(axis=0).mean()**.5))


def run(scenes, before, after, output):
    output.mkdir(parents=True, exist_ok=False)
    report = {}
    for name, viewer in (("bsdf", before), ("combined", after)):
        report[name] = measure(scenes, viewer, output/name)
        save(output/"area.json", report)
    a, b = report.values()
    require(abs(b["mean"]/a["mean"]-1) <= .05, "area energy")
    require(b["deviation"] <= .70*a["deviation"], "area light noise")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("scenes", "before", "after", "output"):
        parser.add_argument(key, type=Path)
    run(**vars(parser.parse_args()))
