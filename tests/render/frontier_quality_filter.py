"""Compare the exact native-AA sample mean and the reconstructed output."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import save
from frontier_lab import Lab, compare_views, require
from frontier_quality_compare import references, metrics, convergence, ROI, digest
from frontier_quality_cross import SOURCES
from frontier_wavefront import lines


def run(root, viewer, output, views, hardware=False):
    output.mkdir(parents=True, exist_ok=False)
    report = dict(viewer=digest(viewer), tvb2=not hardware, views={}, failures=[])
    for name in views:
        cross = name in SOURCES
        scenes = root/"F01/scenes"/name if cross else root/"Q03/scene"
        refs = root/("F01/references" if cross else "Q04")/name
        (a,b), sources = references(refs, scenes/(name+".gltf"))
        if cross:
            delta = np.abs(a-b)
            require(np.isfinite(delta).all() and abs(a.mean()/b.mean()-1)<.01, "reference noise")
        else:
            require(convergence(metrics(a,b,name)), "reference noise")
        lab = Lab(viewer, output/name, (960,540), scenes=scenes)
        row = report["views"][name] = dict(sources=sources)
        first = None
        jitter = None
        for view in ("RawMean","Beauty"):
            image, info = lab.run(name, view, tvb2=int(not hardware), rt_samples=4, rt_frames=32, rt_bounces=3,
                                  cycles_lights=1, rt_motion=0, rt_view=view)
            require(info["tvb2_active"] == (not hardware) and info["mode"]=="HybridRT"
                    and info["rays_per_lobe"]==4 and info["max_bounces"]==3
                    and info["cycles_lights"] and info["camera"]=="scene"
                    and not info["light_edits"] and info["environment_intensity"]==0,
                    "unexpected visibility, camera, lighting or budget")
            first = first or info
            compare_views(info, first, ("rt_seed","rays_per_lobe","max_bounces","rt_frames"))
            require(info["denoiser"]=="MTL4FXTemporalDenoisedScaler" and info["channel"]==view
                    and info["color_space"]=="scene-linear sRGB" and info["rt_frames"]==32
                    and info["denoised"]==(view=="Beauty"), "wrong MetalFX readout")
            log = (output/name/view/"render.log").read_text()
            offsets = [r["jitter"] for r in lines(log,"FrontierRT","jitter")]
            require(len(offsets)==32 and len(set(offsets))>=16 and
                    (jitter is None or jitter==offsets), "different subpixel positions")
            jitter = offsets
            target = (a+b)*.5
            if cross:
                y = [.2126,.7152,.0722]
                ref = float((target@y).mean())
                require(ref>0 and np.isfinite(image).all(), "invalid energy")
                test = float((image@y).mean())
                regions = dict(full=dict(test=test,reference=ref,bias=test/ref-1,limit=.05))
            else:
                regions = metrics(image, target, name)["regions"]
            row[view] = regions
            for key, region in regions.items():
                if abs(region["bias"]) > region["limit"]:
                    report["failures"].append(f"{name}/{view}/{key}")
            save(output/"filter.json", report)
        row["change"] = {k:(v["test"]-row["RawMean"][k]["test"])/v["reference"]
                         for k,v in row["Beauty"].items()}
        save(output/"filter.json", report)
    require(not report["failures"], str(report["failures"]))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("root", "viewer", "output"):
        parser.add_argument(key, type=Path)
    parser.add_argument("--views", choices=[*ROI, *SOURCES], nargs="+",
                        default=["cornell", "sponza", "west", "cafe", "lamps", "interior", "paving", "arcade", "sanmiguel"])
    parser.add_argument("--hardware", action="store_true")
    run(**vars(parser.parse_args()))
