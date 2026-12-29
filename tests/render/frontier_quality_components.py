"""Diagnose historical energy changes using independent Cycles component passes."""
from argparse import ArgumentParser
from pathlib import Path

import numpy as np
import OpenEXR

from frontier_fixtures import save
from frontier_lab import read, require
from frontier_quality_suite import digest


def component(path, name, seed, scene):
    meta = read(path.with_suffix(".json"))
    require(meta["exr_sha256"] == digest(path) and meta["sha256"] == digest(scene)
            and meta["seed"] == seed and meta["samples"] >= 1024
            and not meta["denoised"] and not meta["adaptive"]
            and meta["bounces"] == 3, "invalid component source")
    file = OpenEXR.File(str(path), separate_channels=True)
    parts = {p.name(): p.channels for p in file.parts}

    def rgb(label):
        prefix = "ViewLayer." + label
        value = np.stack([parts[prefix][prefix + "." + c].pixels for c in "RGB"], axis=2)
        require(value.shape == (90, 160, 3) and np.isfinite(value).all(), "invalid pass")
        return value.astype(float)

    # Cycles stores the albedo separately. This reconstruction is a
    # diagnostic at antialiased edges where coverage may be correlated.
    return rgb(name) * rgb(name.split()[0] + " Color")


def run(historical, references, output):
    sampling = read(historical/"sampling.json")
    rows = {}
    for key, case in sampling["cases"].items():
        name = "Glossy Direct" if key == "mirror" else "Diffuse Indirect"
        means = [float(component(references/key/f"cycles-{seed}.exr", name, seed,
                                 historical/"scenes"/(key+".gltf")).mean())
                 for seed in (4111, 12345)]
        target = sum(means) / len(means)
        require(target > 0, "no signal")
        rows[key] = dict(component=name, means=means, relative_noise=abs(means[0]-means[1])/target,
                         before=case["before"]["mean"]/target-1,
                         after=case["after"]["mean"]/target-1)
    save(output, dict(before=sampling["before"], after=sampling["after"], cases=rows))
    require(all(r["relative_noise"] < .02 for r in rows.values()), "inconclusive component reference")


if __name__ == "__main__":
    cli = ArgumentParser(description=__doc__)
    for arg in ("historical", "references", "output"):
        cli.add_argument(arg, type=Path)
    run(**vars(cli.parse_args()))
