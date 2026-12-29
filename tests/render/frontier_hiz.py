"""F02. A smaller depth target must never cull a visible surface."""
import argparse
from pathlib import Path

import numpy as np

from frontier_geometry import command
from frontier_lab import Lab, compare_views, heatmap, require, save
from frontier_lod import Directory


def capture(args):
    root = args.root
    lab = Lab(args.viewer, root, (960, 540), args.scene.parent)
    lab.env["MGIP_FRONTIER_STREAM_TRACE"] = "1"
    pair = root/"sponza.fscene", root/"sponza.fvg"
    directory = command(lab.viewer, args.scene, "--build-geometry", pair[1], "--scene-data", pair[0])
    leaves = Directory(pair[1]).leaves
    report = dict(archive=directory, comparisons={}, failures=[])
    # A 405-texel height also exercises a partially covered bottom mip row.
    for scale, size in ((.5, (480, 270)), (.75, (720, 405))):
        for route in ("source", "hardware", "stream"):
            for channel in ("Depth", "Normal", "Albedo"):
                name = f"{route}-{size[0]}-{channel}"
                vb = int(route != "hardware")
                config = dict(tvb2=vb, vb_materials=vb, frustum=1, rt_denoise=0, rt_upscale=0,
                              rt_frames=8, rt_view=channel, rt_seed=4111, rt_reuse="Off",
                              rt_bounces=1, rt_samples=1, scale=scale, raw_extent=size)
                if route == "stream":
                    config.update(geometry=pair, geometry_cut="stream", vg_lod_px=0,
                                  vt_stream=1, vt_storage="Atlas", rt_frames=168)
                row = {}
                for enable in (0, 1):
                    image, meta = lab.run(args.scene.stem, name+f"-{enable}", occlusion=enable, **config)
                    require(meta["async_visibility"] == bool(vb), name+" wrong VB2 path")
                    if route == "stream":
                        stream = meta["stream"]
                        cull = stream["culling"]
                        require(stream["ready"] and stream["pages"] == leaves and
                                cull["input"] == len(leaves) and cull["frame"] == stream["frame"] and
                                cull["token"] > 0 and cull["frustum"] > 0 and
                                cull["visible"]+cull["occlusion"]+cull["frustum"] == cull["input"],
                                name+" incomplete or stale geometry")
                        if enable:
                            require(cull["tested"] >= cull["occlusion"] > 0, name+" no actual culling")
                        else:
                            require(cull["candidates"] == cull["tested"] == cull["occlusion"] == 0,
                                    name+" occlusion in control")
                        row["enabled" if enable else "disabled"] = cull
                    if not enable:
                        baseline, original = image, meta
                compare_views(original, meta, ("rt_seed", "channel", "materials", "primitives", "render_width",
                                                "render_height", "scene_uploads", "rt_frames", "denoiser"))
                row["error"] = heatmap(root, name, baseline, image)
                changed = np.any(baseline != image, axis=-1)
                row["changed_pixels"] = int(changed.sum())
                if changed.any():
                    y, x = np.argwhere(changed)[0]
                    row["first"] = dict(x=int(x), y=int(y), before=baseline[y,x].tolist(), after=image[y,x].tolist())
                    report["failures"].append(name)
                report["comparisons"][name] = row
                print(name, row["changed_pixels"], flush=True)
                save(root/"hiz.json", report)
    require(not report["failures"], "Hi-Z removed visible geometry "+str(report["failures"]))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("root", type=Path)
    parser.add_argument("--scene", type=Path, default=Path("out/sponza/camera.gltf"))
    capture(parser.parse_args())
