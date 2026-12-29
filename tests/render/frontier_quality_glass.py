"""Isolate analytic and mesh shadows through adjacent dielectric interfaces."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, camera, save
from frontier_lab import Lab, require
from frontier_quality_suite import read, digest
from frontier_quality_compare import load
from frontier_quality_panels import LIGHT

PANEL = {"clear": None, "opaque": 0, "thin": 1, "volume": 1, "partial": .5}


def make(root):
    root.mkdir(parents=True, exist_ok=False)
    for lamp in ("sun", "mesh"):
        for kind, transmission in PANEL.items():
            scene = Scene(root, lamp+"-"+kind)
            scene.doc["cameras"][0]["perspective"]["aspectRatio"] = 16/9
            scene.doc["nodes"][0]["matrix"] = camera((0, 0, 6))
            if lamp == "sun":
                angle = np.pi/8
                scene.doc.update(extensionsUsed=[LIGHT], extensions={
                    LIGHT: dict(lights=[dict(type="directional", intensity=683, color=[1]*3)])})
                scene.node(name="sun", rotation=[0, np.sin(angle), 0, np.cos(angle)],
                           extensions={LIGHT: dict(light=0)})
            else:
                scene.add(scene.material((0.,)*3, emit=(1.,)*3), (4, 0, 4), (1., 1., .05))
            scene.add(scene.material((.5,)*3, .8), (0, 0, -.05), (18, 18, .1))
            if transmission is not None:
                ext = {"KHR_materials_transmission": dict(transmissionFactor=transmission)}
                if kind == "volume":
                    ext["KHR_materials_volume"] = dict(thicknessFactor=.1)
                mat = scene.material((1.,)*3, 0., doubleSided=True, extensions=ext)
                scene.add(mat, (2, 0, 2), (2., 3., .1))
            scene.finish("Slab between source and receiver, camera sees unobstructed receiver")


def run(root, viewer, output, mode):
    output.mkdir(parents=True, exist_ok=False)
    lab = Lab(viewer, output, size=(160, 90), scenes=root/"scenes")
    options = (dict(pt_samples=256, pt_bounces=4) if mode=="PathTracing" else
               dict(rt_frames=32, rt_samples=4, rt_motion=0, rt_bounces=3))
    report = {}
    for lamp in ("sun", "mesh"):
        for kind in PANEL:
            name = lamp+"-"+kind
            samples = []
            for seed in (4111, 12345):
                path = root/name/f"cycles-{seed}.exr"
                info = load(path.with_suffix(".json"))
                require(info["sha256"] == digest(root/"scenes"/(name+".gltf")) and
                        info["exr_sha256"] == digest(path) and info["seed"] == seed and
                        info["samples"] >= 1024 and not info["denoised"], "invalid Cycles")
                samples.append(read(path))
            image, _ = lab.run(name, name, mode=mode, cycles_lights=1, **options)
            a, b, test = [float(im[41:49, 76:84].mean()) for im in (*samples, image)]
            ref = .5*(a+b)
            if kind == "clear":
                clear = ref
                require(clear > 0, "unlit receiver")
            report[name] = dict(seeds=[a,b], test=test, error=(test-ref)/clear,
                                noise=abs(a-b)/clear)
            save(output/"ratios.json", report)
    require(all(row["noise"] < .02 for row in report.values()), "inconclusive reference")
    require(all(abs(row["error"]) <= .10 for row in report.values()), "shadow energy")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("root", type=Path)
    cli.add_argument("--viewer", type=Path)
    cli.add_argument("--output", type=Path)
    cli.add_argument("--mode", choices=("PathTracing", "HybridRT"), default="HybridRT")
    args = cli.parse_args()
    if args.viewer:
        run(**vars(args))
    else:
        make(args.root/"scenes")
