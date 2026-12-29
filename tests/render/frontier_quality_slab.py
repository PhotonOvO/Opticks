"""Audit the straight-ray lower bound against the frozen volume reference.

This is a diagnostic. It never changes either the optics or the Cycles gate.
"""
from argparse import ArgumentParser
from pathlib import Path
import math

import numpy as np

from frontier_fixtures import save
from frontier_lab import Lab, read, require
from frontier_quality_suite import digest


def slab_transmission(cosine, ior):
    ct = math.sqrt(1 - (1 - cosine ** 2) / ior ** 2)
    rs = (cosine - ior * ct) / (cosine + ior * ct)
    rp = (ct - ior * cosine) / (ct + ior * cosine)
    return (1 - .5 * (rs ** 2 + rp ** 2)) ** 2


def run(root, viewer, output):
    scenes = root / "H08/long/scenes"
    doc = read(scenes / "sun-volume.gltf")
    light, = [n for n in doc["nodes"] if "KHR_lights_punctual" in n.get("extensions", {})]
    x, y, _, _ = light["rotation"]
    material, = [m for m in doc["materials"] if "KHR_materials_volume" in m.get("extensions", {})]
    ext = material["extensions"]
    volume = ext["KHR_materials_volume"]
    pbr = material["pbrMetallicRoughness"]
    require(pbr["baseColorFactor"] == [1]*4 and pbr["roughnessFactor"] == 0 and
            pbr["metallicFactor"] == 0 and volume["thicknessFactor"] > 0 and
            "attenuationDistance" not in volume and
            ext["KHR_materials_transmission"]["transmissionFactor"] == 1, "not a clear slab")
    expected = slab_transmission(1 - 2 * (x*x + y*y), ext.get("KHR_materials_ior", {}).get("ior", 1.5))
    source = output.parent / "glass"
    refs = read(source / "ratios.json")
    output.mkdir(parents=True, exist_ok=False)
    lab = Lab(viewer, output, size=(160, 90), scenes=scenes)
    report = dict(viewer=digest(viewer), expected=expected, direct={})
    for key in ("sun-clear", "sun-volume"):
        for seed in (4111, 12345):
            meta = read(root/"H08/long"/key/f"cycles-{seed}.json")
            require(meta["sha256"] == digest(scenes/(key+".gltf")), "fixture mismatch")
        image, meta = lab.run(key, key, cycles_lights=1, rt_view="DirectDiffuse",
                              rt_frames=32, rt_bounces=3, rt_motion=0, rt_samples=4)
        require(meta["channel"] == "DirectDiffuse" and not meta["denoised"], "wrong channel")
        report["direct"][key] = float(image[41:49, 76:84].mean())
    base = report["direct"]["sun-clear"]
    require(base > 0, "unlit control")
    report["transmission"] = report["direct"]["sun-volume"] / base
    report["direct_lower_bound"] = (expected - .01) * base
    report["beauty_upper_bound"] = float(np.mean(refs["sun-volume"]["seeds"]) +
                                          .10 * np.mean(refs["sun-clear"]["seeds"]))
    report["disjoint"] = report["direct_lower_bound"] > report["beauty_upper_bound"]
    save(output/"bounds.json", report)
    require(abs(report["transmission"] - expected) < .01, "slab attenuation")
    require(not report["disjoint"], "direct lower bound exceeds Cycles Beauty upper bound")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    for key in ("root", "viewer", "output"):
        parser.add_argument(key, type=Path)
    run(**vars(parser.parse_args()))
