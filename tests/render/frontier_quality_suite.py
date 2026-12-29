"""Reproducible offline Bistro benchmark. All scene inputs are relative to west.gltf."""
import argparse
import json
import os
from pathlib import Path

import numpy as np

from frontier_lab import require, run_viewer, validation_errors
from frontier_preview import digest
from frontier_fixtures import save
from frontier_quality import read

VIEWS = {
    "west": None,  # retain the exact legacy Blender orientation
    "cafe": ((-15.4, 1.6, 5.2), (-10.4, 1.95, 5.1)),
    "lamps": ((-13.5, 1.5, 7.5), (-11.9, 2.37, 7.4)),
    "interior": ((-9.3, 1.6, 5.7), (-6.7, 1.4, 3.1)),
    "paving": ((-20.3, 1.2, 7.2), (-15.3, 0.18, 6.8)),
    "arcade": ((-16.5, 1.8, 11.6), (-10.3, 1.8, 18.8)),
}
MODES = {
    "hybrid": ["frontier_mode=HybridRT", "tvb2=1", "rt_frames=32", "rt_samples=4", "rt_bounces=3"],
    "pt": ["frontier_mode=PathTracing", "pt_samples=256", "pt_bounces=4"],
}


def rotation(eye, target):
    x, y, z = np.subtract(target, eye)
    horizontal = np.hypot(x, z)
    require(horizontal > 0, "vertical camera needs explicit roll")
    pitch = .5 * np.arctan2(y, horizontal)
    yaw = .5 * np.arctan2(-x, -z)
    return [np.cos(yaw)*np.sin(pitch), np.sin(yaw)*np.cos(pitch),
            -np.sin(yaw)*np.sin(pitch), np.cos(yaw)*np.cos(pitch)]


def prepare(folder):
    scene = json.loads((folder/"west.gltf").read_text())
    node, = [n for n in scene["nodes"] if n.get("camera")==0]
    paths = [i["uri"] for i in scene["images"] + scene["buffers"]]
    require(all((folder/p).resolve().is_relative_to(folder.resolve()) for p in paths), "external URI")
    for name, pose in VIEWS.items():
        if pose:
            node.update(name=name, translation=pose[0], rotation=rotation(*pose))
            save(folder/(name+".gltf"), scene)
    save(folder/"inputs.json", {p:digest(folder/p) for p in paths+[n+".gltf" for n in VIEWS]})


def capture(viewer, folder, root, views, modes):
    inputs = json.loads((folder/"inputs.json").read_text())
    require(all(digest(folder/k)==v for k,v in inputs.items()), "scene changed")
    env = dict(os.environ, MGIP_STRICT_HDR="1", MGIP_FRONTIER_DENOISER="metalfx")
    for view in views:
        scene = folder/(view+".gltf")
        for mode in modes:
            out = root/view/mode
            out.mkdir(parents=True, exist_ok=False)
            image = out/"image.exr"
            cmd = [str(viewer), str(scene), "--scene-camera", "--extent", "960x540",
                   "--output", str(out/"image.png"), "--hdr", str(image),
                   "pipeline=Frontier", "cycles_lights=1", *MODES[mode]]
            save(out/"request.json", dict(command=cmd, viewer=digest(viewer),
                 inputs=digest(folder/"inputs.json"), scene=digest(scene)))
            print(view, mode, flush=True)
            run_viewer(cmd, out, env, 600)
            errors = validation_errors((out/"render.log").read_text(),env)
            require(not errors, str(errors[:2]))
            meta = json.loads(image.with_suffix(".exr.json").read_text())
            require(meta["backend"]=="metal" and meta["camera"]=="scene" and meta["cycles_lights"]
                    and meta["environment_intensity"]==0 and meta["exposure"]==1, "lighting mismatch")
            if mode=="hybrid":
                require(meta["mode"]=="HybridRT" and meta["tvb2_active"] and meta["rt_frames"]==32
                        and meta["rays_per_lobe"]==4 and meta["max_bounces"]==3 and meta["denoised"]
                        and meta["denoiser"]=="MTL4FXTemporalDenoisedScaler"
                        and (meta["render_width"],meta["render_height"])==(960,540), "Hybrid path")
            else:
                require(meta["mode"]=="PathTracing" and meta["spp"]==256 and meta["max_bounces"]==4
                        and not meta["denoised"] and meta["converged"], "PT path")
            data = read(image)
            require(data.shape==(540,960,3) and data.std()>1e-5, "invalid image")
            save(out/"verified.json", dict(image=digest(image), metadata=digest(image.with_suffix(".exr.json")),
                                             request=digest(out/"request.json")))


if __name__=="__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("scene", type=Path)
    cli.add_argument("--viewer", type=Path)
    cli.add_argument("--output", type=Path)
    cli.add_argument("--views", choices=VIEWS, nargs="+", default=list(VIEWS))
    cli.add_argument("--modes", choices=MODES, nargs="+", default=["hybrid"])
    args = cli.parse_args()
    if args.viewer and args.output:
        capture(args.viewer, args.scene, args.output, args.views, args.modes)
    elif args.viewer or args.output:
        cli.error("supply both --viewer and --output")
    else:
        prepare(args.scene)
