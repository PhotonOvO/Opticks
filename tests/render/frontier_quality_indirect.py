"""Isolate three indirect bounces using the existing Cornell depth series."""
from argparse import ArgumentParser
from pathlib import Path

import numpy as np

from frontier_fixtures import save
from frontier_lab import Lab, require
from frontier_wavefront import lines
from frontier_preview import pixels
from frontier_quality_compare import camera_pose, load
from frontier_quality_suite import digest, read

PATCHES = {"full": np.s_[:,:], "red": np.s_[20:46,54:63], "green": np.s_[20:46,97:106],
           "wall": np.s_[21:31,72:90], "contact": np.s_[55:61,79:88]}


def summary(rgb):
    report = {}
    for name, patch in PATCHES.items():
        color = rgb[patch].mean(axis=(0,1),dtype=float)
        report[name] = dict(rgb=color.tolist(), y=float(color@[.2126,.7152,.0722]))
    return report


def run(root, viewer, output, native_aa=False, cache=False, extended=False):
    output.mkdir(parents=True,exist_ok=False)
    scenes = root/"F01/scenes/cornell"
    source = digest(scenes/"cornell.gltf")
    refs = []
    for seed in (4111,12345):
        pair = []
        for depth in (0,3):
            path = root/"P05/depth-cycles"/str(depth)/f"cycles-{seed}.exr"
            m = load(path.with_suffix(".json"))
            require(m["seed"]==seed and m["bounces"]==depth and m["samples"]>=1024
                    and not m["denoised"] and m["exr_sha256"]==digest(path)
                    and m["sha256"]==source, "changed reference")
            pair.append(read(path))
        refs.append(pair[1]-pair[0])
    target = summary(np.mean(refs,axis=0))
    seeds = (31,103,*range(14)) if extended else (31,103)
    report = dict(cache=cache, cycles=target,viewer=digest(viewer),failures=[],
                  seeds=seeds, streams={}, standard_error={})
    noise = [summary(x) for x in refs]
    report["noise"] = {k:abs(noise[0][k]["y"]-noise[1][k]["y"])/v["y"] for k,v in target.items()}
    archived = root/"P07/first"
    if archived.is_dir():
        def archive(depth, seed):
            return pixels(archived/f"depth-{depth}-{seed}"/"image.pfm")
        report["historical_indirect"] = summary(np.mean(
            [archive(4,s)-archive(1,s) for s in (31,103)],axis=0))
    save(output/"indirect.json",report)
    lab = Lab(viewer,output,(160,90),scenes=scenes)
    lab.env["MGIP_FRONTIER_JITTER_LIGHTING"] = str(int(native_aa))
    sequence = None
    # Invert the Blender Y-up to Z-up basis conversion.
    pose = np.eye(4)
    pose[:3] = camera_pose(load(scenes/"cornell.gltf"))[[0,2,1]]
    pose[2] *= -1
    matrix = pose.T.flatten().tolist()
    for vb in (0,1):
        results = []
        for seed in seeds:
            components = []
            for channel in ("IndirectDiffuse","IndirectSpecular"):
                name = f"{channel}-{seed}-{vb}"
                frames = lab.run("cornell",name,sequence=[dict(camera=matrix)]*32,
                                 rt_view=channel,tvb2=vb,rt_frames=1,rt_bounces=3,
                                 rt_cache=int(cache),rt_samples=4,rt_seed=seed,rt_motion=0,cycles_lights=1)
                require(len(frames)==32 and all(m["channel"]==channel and
                        m["tvb2_active"]==bool(vb) and not m["denoised"] for _,m in frames),
                        "wrong path")
                offsets = [row["jitter"] for row in lines((output/name/"render.log").read_text(),
                                                          "FrontierRT","jitter")]
                if cache:
                    counters = lines((output/name/"render.log").read_text(),"FrontierRT","cache_hits")
                    require(len(counters)==32 and sum(int(row["cache_hits"]) for row in counters)>0,
                            "no measured cache hits")
                sequence = sequence or offsets
                require(len(offsets)==32 and offsets==sequence and
                        (len(set(offsets))>=16 if native_aa else set(offsets)=={"0.00000,0.00000"}),
                        "inconsistent primary coverage")
                report["jitter"] = sequence
                components.append(np.mean([frame for frame,_ in frames],axis=0,dtype=float))
            results.append(sum(components))
        rows = [summary(image) for image in results]
        report["streams"][str(vb)] = {
            key: [row[key]["y"]/target[key]["y"] - 1 for row in rows] for key in target
        }
        report["standard_error"][str(vb)] = {
            key: float(np.std(biases,ddof=1)/np.sqrt(len(biases)))
            for key,biases in report["streams"][str(vb)].items()
        }
        estimate = summary(np.mean(results,axis=0))
        report[str(vb)] = estimate
        for k,v in estimate.items():
            v["bias"] = v["y"]/target[k]["y"]-1
            if abs(v["bias"])>(.05 if k=="full" else .10) or report["noise"][k]>.02:
                report["failures"].append([vb,k])
        if not (estimate["red"]["rgb"][0]>estimate["red"]["rgb"][1] and
                estimate["green"]["rgb"][1]>estimate["green"]["rgb"][0] and
                estimate["contact"]["y"]<estimate["wall"]["y"]):
            report["failures"].append([vb,"color transfer or contact"])
        save(output/"indirect.json",report)
    require(not report["failures"], str(report["failures"]))


if __name__=="__main__":
    parser = ArgumentParser(description=__doc__)
    for arg in ("root","viewer","output"):
        parser.add_argument(arg,type=Path)
    parser.add_argument("--cache",action="store_true")
    parser.add_argument("--native-aa",action="store_true")
    parser.add_argument("--extended",action="store_true")
    run(**vars(parser.parse_args()))
