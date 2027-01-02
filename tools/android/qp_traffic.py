"""Integrate device-wide QProfiler rates across isolated Turnip commands.

Only two API reads wholly in the gaps between adjacent Opticks commands
may bound a command. No interval is split at a pass, switch or frame edge.
"""
import argparse
import csv
import json
import math
from bisect import bisect_left, bisect_right
from collections import Counter
from pathlib import Path

import gpu_layers
import qp_timeline as qp
from opaque_probe import SWEEPS, extract

RATES = {
    "read_bytes": "Read Total (Bytes/sec)",
    "write_bytes": "Write Total (Bytes/sec)",
    "vertex_bytes": "Vertex Memory Read (Bytes/Second)",
    "vertices": "Vertices Shaded / Second",
    "primitives": "Pre-clipped Polygons/Second",
    "fragments": "Fragments Shaded / Second",
}


def integrate(points, first, last, key):
    """Extrema over all shared latch times in API calls, conditional on interval rates."""
    if not 0 <= first < last < len(points):
        raise ValueError("Need two bounding reads")
    # Each inner time t[i] occurs in adjacent intervals with coefficient
    # rate[i] - rate[i+1]. It cannot be both early and late in the same sum.
    total = radius = previous = 0.0
    origin = points[first][0]
    for i in range(first, last + 1):
        before, after, _ = points[i]
        if after < before or (i > first and before <= points[i - 1][1]):
            raise ValueError("Unordered API timestamps")
        following = points[i + 1][2].get(key) if i < last else 0.0
        if following is None or not math.isfinite(following) or following < 0:
            raise ValueError(f"Invalid rate: {key}")
        weight = (previous - following) / 1e9
        total += weight * ((before - origin) + (after - before) / 2)
        radius += abs(weight) * (after - before) / 2
        previous = following
    return total - radius, total, total + radius


def brackets(starts, ends, prior_end, start, end, next_start, pad):
    """Pick the nearest complete read on each side with no adjacent command."""
    if pad < 0 or len(starts) != len(ends):
        raise ValueError("Invalid guard or sample arrays")
    i = bisect_right(ends, start - pad) - 1
    j = bisect_left(starts, end + pad)
    if (start >= end or i < 0 or j >= len(starts) or i >= j or
            starts[i] < prior_end + pad or ends[j] > next_start - pad):
        return None
    return i, j


def estimate(points, commands, frames, epoch):
    """Require the immediate neighbors in the same clock epoch, even across missing anchors."""
    pad = epoch["guard_ns"] + epoch["max_clock_error_ns"]
    offset = epoch["offset_ns"]
    starts = [before - offset for before, _, _ in points]
    ends = [after - offset for _, after, _ in points]
    metrics = {name: key for name, key in RATES.items() if key in points[0][2]}
    if not any(key.endswith("_bytes") for key in metrics):
        raise ValueError("Need a memory rate counter")
    ids = {row["frame"] for row in frames}
    rejected = Counter()
    coverage = {}
    rows = []
    for frame in frames:
        fid = frame["frame"]
        key = frame["mode"], frame["vs"], frame["fs"]
        group = coverage.setdefault(key, dict(probe_mode=key[0], vs=key[1], fs=key[2], matched=0, included=0))
        group["matched"] += 1
        if fid - 1 not in ids or fid + 1 not in ids:
            rejected["unverified_neighbor"] += 1
            continue
        begin, end = commands[fid - 1]
        match = brackets(starts, ends, commands[fid - 2][1], begin, end, commands[fid][0], pad)
        if match is None:
            rejected["no_complete_gap_read"] += 1
            continue
        first, last = match
        a = (starts[first] + ends[first]) / 2
        b = (starts[last] + ends[last]) / 2
        row = dict(frame=fid, probe_mode=frame["mode"], vs=frame["vs"], fs=frame["fs"],
                   first_read=first, last_read=last, samples=last - first,
                   command_ms=(end - begin) / 1e6, switch_ms=frame["command_switch_ms"],
                   window_ms=(b - a) / 1e6, lead_ms=(begin - a) / 1e6, lag_ms=(b - end) / 1e6)
        for name, key in metrics.items():
            low, mid, high = integrate(points, first, last, key)
            row.update({name: mid, f"{name}_low": low, f"{name}_high": high})
        group["included"] += 1
        rows.append(row)
    if not rows:
        raise ValueError("No isolated commands with verified neighbors and complete bounding reads")
    return rows, dict(included=len(rows), matched_frames=len(frames), excluded=dict(rejected),
                      rates=metrics, programs=list(coverage.values()), guard_with_clock_error_ns=pad,
                      scope="Device-wide command envelope, includes switches and both margins")


def analyze(folder, entries, guard_ns=30_000, sweep=None):
    frames, _, epoch = qp.align(folder, entries, sweep=sweep, guard_ns=guard_ns)
    commands = []
    extract(folder / "trace.txt", command_windows=commands)
    rows, info = estimate(qp.read_samples(folder / "qp.csv"), commands, frames, epoch)
    return rows, dict(**info, epoch=epoch, sweep=sweep)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--isa", required=True, type=Path)
    parser.add_argument("--sweep", type=int, choices=sorted(SWEEPS))
    parser.add_argument("--guard-ns", type=int, default=30_000)
    args = parser.parse_args()
    isa = gpu_layers.compile_stats(args.isa)
    if isa["errors"]:
        parser.error("Incomplete shader export")
    rows, info = analyze(args.folder, isa["executables"], args.guard_ns, args.sweep)
    with (args.folder / "qp_traffic.csv").open("w", encoding="utf8", newline="") as target:
        writer = csv.DictWriter(target, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    (args.folder / "qp_traffic.json").write_text(json.dumps(info, indent=2), encoding="utf8")
    print(info["scope"], len(rows), "/", info["matched_frames"], "excluded", info["excluded"])


if __name__ == "__main__":
    main()
