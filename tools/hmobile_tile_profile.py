"""Summarize fixed-camera --tile-profile windows. These are inclusive GPU times."""
import argparse
import csv
import math
from statistics import median

VIEWS = ("Full", "Base color", "Local lights", "Sun", "Diffuse probes", "Full repeat")


SPLIT_VIEWS = ("Full", "Base color", "Opaque base", "Masked base", "Sky only",
               "Local lights", "Sun", "Diffuse probes", "No local", "Full repeat")


HEAVY_VIEWS = ("Full", "Base color", "Opaque base", "Masked base", "Sky only",
               "Opaque lit", "No probe resolve", "Diffuse probes", "No local", "Full repeat")


def summarize(path, split=False, heavy=False):
    split = split or heavy
    views = HEAVY_VIEWS if heavy else SPLIT_VIEWS if split else VIEWS
    samples = [[] for _ in views]
    seen = set()
    start = previous = None
    with open(path, encoding="utf-8", newline="") as stream:
        for row in csv.DictReader(stream):
            t = float(row["present_s"])
            if not math.isfinite(t) or (previous is not None and t <= previous):
                raise ValueError("Invalid presentation time")
            if start is None:
                start = t
            previous = t
            phase, offset = divmod(t - start, 5)
            # Exclude late GPU readback and temporal history at each transition.
            if split:
                phase, offset = divmod(offset, 0.5)
                if not 0.15 <= offset < 0.45:
                    continue
            elif phase >= len(samples) or not 0.5 <= offset < 4.8:
                continue
            serial = int(row["profile_serial"])
            ms = float(row["tile_gpu_ms"])
            if serial > 0 and serial not in seen and math.isfinite(ms) and ms > 0:
                samples[int(phase)].append(ms)
                seen.add(serial)
    if start is None or previous - start < 30 or not all(samples):
        raise ValueError("Incomplete 30-second tile profile")
    for label, values in zip(views, samples):
        print(f"{label:16} {len(values):4} samples, median {median(values):.3f} ms, "
              f"P95 {sorted(values)[math.ceil(0.95*len(values))-1]:.3f} ms")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--heavy", action="store_true", help="Read the 25 s camera --tile-heavy diagnostics")
    mode.add_argument("--split", action="store_true", help="Read interleaved --tile-split diagnostics")
    args = parser.parse_args()
    try:
        summarize(args.csv, args.split, args.heavy)
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.error(str(error))
