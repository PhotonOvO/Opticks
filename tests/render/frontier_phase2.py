"""Serial Metal 4 scene virtualization tests, followed by continuous camera travel."""
import argparse
from pathlib import Path

from frontier_phase1 import run_suite


def cases(scene, masked):
    source = ["--scene", str(scene)]
    return {
        "geometry": ("geometry", source),
        "upload": ("geometry", ["--test", "upload", *source]),
        "dag": ("dag", source),
        "dag-gpu": ("dag", ["--gpu", *source]),
        "residency": ("residency", source),
        "lod": ("lod", source),
        "lod-move": ("lod_transition", []),
        "virtual": ("virtual", []),
        "feedback": ("texture_feedback", ["--sparse"]),
        "stream": ("texture_stream", ["--sparse"]),
        "lighting": ("texture_stream", ["--sparse", "--lighting"]),
        "rt": ("ray_stream", []),
        "align": ("ray_alignment", ["--masked", str(masked)]),
        "motion": ("ray_motion", []),
        "budget": ("joint_budget", ["--sparse"]),
        "travel": ("scene_joint", []),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("root", type=Path)
    parser.add_argument("--scene", type=Path, default=Path("out/sponza/camera.gltf"))
    parser.add_argument("--masked", type=Path, default=Path("out/ddgi-check/frontier-masked.gltf"))
    parser.add_argument("--only", nargs="+", choices=cases("", ""))
    args = parser.parse_args()
    if args.root.exists() and any(args.root.iterdir()):
        parser.error("use a new output directory to preserve prior evidence")
    tests = cases(args.scene, args.masked)
    run_suite(args, {key: tests[key] for key in args.only or tests}, separate_logs=True)


if __name__ == "__main__":
    main()
