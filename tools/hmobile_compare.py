"""Report raw MetalFX and presented RGB differences for Opticks diagnostic captures."""
import argparse
import csv
import sys
from pathlib import Path

import numpy as np


def frame(folder, name, fmt):
    dtype = np.uint8 if fmt == "bgra" else "<f2"
    data = np.fromfile(folder / f"{name}.{fmt}", dtype=dtype).reshape(1080, 1920, 4)
    rgb = data[:, :, :3].astype(np.float32)
    if not np.isfinite(rgb).all():
        raise ValueError(f"Non-finite color in {folder}/{name}.{fmt}")
    return rgb


def compare(a, b, pairs):
    writer = csv.writer(sys.stdout)
    writer.writerow(["format", "reference", "candidate", "mean_abs", "p99_abs", "max_abs",
                     "max_x", "max_y", "mean_abs_delta_change"])
    for fmt in ("bgra", "rgba16f"):
        prior = None
        for left, right in pairs:
            delta = frame(b, right, fmt) - frame(a, left, fmt)
            error = np.abs(delta)
            y, x, _ = np.unravel_index(error.argmax(), error.shape)
            change = "" if prior is None else float(np.abs(delta-prior).mean())
            writer.writerow([fmt, left, right, float(error.mean()), float(np.percentile(error, 99)),
                             float(error.max()), x, y, change])
            prior = delta if left.startswith("clip") else None


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path, nargs="?")
    parser.add_argument("--clip", choices=(0, 25), type=int)
    args = parser.parse_args()
    if args.clip is not None:
        if not args.candidate:
            parser.error("Clips require both capture folders")
        names = [f"clip{args.clip:02d}-{i:03d}" for i in range(60)]
        pairs = [(name, name) for name in names]
    elif args.candidate:
        pairs = [(name, name) for name in ("full", "repeat", "sun", "local", "all-lights", "no-local")]
    else:
        pairs = [("full", "repeat"), ("local", "all-lights"), ("full", "no-local")]
    compare(args.reference, args.candidate or args.reference, pairs)
