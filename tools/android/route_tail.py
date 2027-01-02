"""Find recurrent GPU tail frames and compare them with nearby frames from the same lap."""

import argparse
import json
import math
import statistics
from bisect import bisect_left, bisect_right
from pathlib import Path

from compare_route_pressure import load_route
from gpu_layers import distribution
from route_pressure import independent
from tile_route import DIRECT_POST_EVENTS, POST_EVENTS


def recurrence(rows, key, threshold, lag):
    """Condition on an observed starting tail and an observed target frame ID."""
    indexed = {r["frame"]: r for r in rows}
    elapsed, eligible = [], 0
    for r in rows:
        other = indexed.get(r["frame"] + lag)
        if r[key] <= 0 or r[key] < threshold or other is None:
            continue
        eligible += 1
        if other[key] > 0 and other[key] >= threshold:
            elapsed.append((other["elapsed"] - r["elapsed"]) * 1000)
    return dict(lag=lag, eligible=eligible, repeats=len(elapsed),
                rate=len(elapsed) / eligible if eligible else None,
                median_elapsed_ms=statistics.median(elapsed) if elapsed else None)


def split_times(r):
    """Separate observed switches once. Unclassified time stays in the residual buckets."""
    try:
        grass = sum(r[k + "_net_ms"] for k in ("grassClear", "grassBlades", "grassSurface"))
        direct = r.get("direct_present", 0)
        if direct and "Present_net_ms" in r:
            raise ValueError("Direct FinalColor cannot also include a Present pass")
        post = sum(r[k + "_net_ms"] for k in (DIRECT_POST_EVENTS if direct else POST_EVENTS))
        parts = dict(grass=grass, opaque=r["opaque_net_ms"], alpha=r["alpha_net_ms"],
                     lighting=r["lighting_net_ms"])
        parts["tile_other"] = r["tile_net_ms"] - sum(parts.values())
        parts.update(post=post, observed_switch=r["switch_min_ms"])
    except KeyError as error:
        raise ValueError("Expected counters from route_pressure.py --post or --direct-post") from error
    parts["outside"] = r["gpu_ms"] - sum(parts.values())
    if any(not math.isfinite(v) or v < -0.001 for v in parts.values()):
        raise ValueError("Inconsistent stage or switch times")
    return parts


def analyze(rows, counters, radius_ms=270):
    if not rows or not math.isfinite(radius_ms) or radius_ms <= 0:
        raise ValueError("Need frame data and a positive neighborhood radius")
    times = [r["elapsed"] for r in rows]
    if (any(not math.isfinite(t) or t < 0 for t in times)
            or times[0] // 120 != times[-1] // 120
            or any(a["frame"] >= b["frame"] or a["elapsed"] >= b["elapsed"]
                   for a, b in zip(rows, rows[1:]))):
        raise ValueError("Select strictly ordered frames from one lap")
    if any(not math.isfinite(r["gpu_ms"]) or r["gpu_ms"] <= 0 for r in rows):
        raise ValueError("Invalid GPU frame time")
    metrics = ["gpu_ms"]
    if counters:
        parts = [split_times(r) for r in rows]
        rows = [dict(r, residual_ms=r["gpu_ms"] - r["switch_min_ms"]) for r in rows]
        metrics.extend(("switch_min_ms", "residual_ms"))
    stats = {k: distribution(r[k] for r in rows) for k in metrics}
    repeats = {k: [recurrence(rows, k, stats[k]["p95"], lag) for lag in range(1, 25)]
               for k in metrics}
    # Equal weight per tail frame, even when some have fewer nearby controls.
    threshold = stats["gpu_ms"]["p95"]
    tails = [i for i, r in enumerate(rows) if r["gpu_ms"] >= threshold]
    pairs = []
    for i in tails:
        lo = bisect_left(times, times[i] - radius_ms / 1000)
        hi = bisect_right(times, times[i] + radius_ms / 1000)
        controls = [j for j in range(lo, hi) if rows[j]["gpu_ms"] < threshold]
        if len(controls) < 5:
            continue
        excess = rows[i]["gpu_ms"] - statistics.fmean(rows[j]["gpu_ms"] for j in controls)
        delta = {}
        if counters:
            delta = {k: x - statistics.fmean(parts[j][k] for j in controls)
                     for k, x in parts[i].items()}
        pairs.append(dict(frame=rows[i]["frame"], controls=len(controls), excess_ms=excess,
                          delta_ms=delta))
    return dict(**stats, recurrence=repeats, radius_ms=radius_ms, tails=len(tails), paired=len(pairs),
                mean_excess_ms=statistics.fmean(p["excess_ms"] for p in pairs) if pairs else None,
                mean_delta_ms={k: statistics.fmean(p["delta_ms"][k] for p in pairs)
                               for k in pairs[0]["delta_ms"]} if pairs else {}, pairs=pairs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--frames", type=int, help="Independent timing log. Omit for hardware counters with post processing.")
    parser.add_argument("--warmup", type=int, default=120)
    parser.add_argument("--window", nargs=2, type=float, required=True, metavar=("START", "STOP"))
    parser.add_argument("--radius-ms", type=float, default=270)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    start, stop = args.window
    if not 0 <= start < stop <= 120:
        parser.error("Use a non-wrapping window within 0..120 seconds")
    if args.frames is None:
        rows = load_route(args.folder, start, stop)
    else:
        rows, info = independent(args.folder, args.frames, args.warmup)
        if info["kind"] != "timing":
            parser.error("Independent timing requires disabled statistics")
        rows = [r for r in rows if start <= r["phase"] < stop]
    result = analyze(rows, args.frames is None, args.radius_ms)
    result.update(window=args.window, kind="counters" if args.frames is None else "timing")
    args.out.write_text(json.dumps(result, indent=2, allow_nan=False), encoding="utf8")
    print(result["kind"], len(rows), "frames,", result["tails"], "at or above GPU P95")


if __name__ == "__main__":
    main()
