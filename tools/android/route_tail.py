"""Find recurrent GPU tail frames and compare them with nearby frames from the same lap."""

import argparse
import json
import math
import statistics
from bisect import bisect_left, bisect_right
from pathlib import Path

from compare_route_pressure import frequency_group, load_route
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
        # Post timers include both sides of the trace markers. A recorded
        # switch there is already in switch_min_ms, but not in the marker
        # overlap subtracted by post_timings. Keep those edges in outside.
        events = DIRECT_POST_EVENTS if direct else POST_EVENTS
        bounded = any(k + "_boundary_ms" in r for k in events)
        post = 0.
        for stage in events:
            edge = r[stage + "_boundary_ms"] if bounded else 0.
            window = r[stage + "_net_ms"] - edge
            if edge < -.0001 or window < -.0001:
                raise ValueError(f"Inconsistent {stage} marker times")
            post += window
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


def opaque_peaks(rows, threshold_mfps, radius_ms=270, tolerance_mhz=3):
    """Audit rate spikes in one validated lap without reclassifying GPU time as a switch."""
    if not all(math.isfinite(x) and x > 0 for x in (threshold_mfps, radius_ms, tolerance_mhz)):
        raise ValueError("Expected positive finite rate, radius and clock tolerance")
    key = "opaque_peak_fragments_per_second"
    if not any(key in r for r in rows):
        raise ValueError("Missing Opaque peak. Regenerate route_pressure with Fragments Shaded / Second")
    times = [r["elapsed"] for r in rows]
    skipped = dict(no_peak=0, switched=0, insufficient_controls=0)
    pairs = []
    for i, row in enumerate(rows):
        if row["opaque_switch_ms"] > 0:
            skipped["switched"] += 1
            continue
        if key not in row:
            skipped["no_peak"] += 1
            continue
        lo = bisect_left(times, times[i] - radius_ms / 1000)
        hi = bisect_right(times, times[i] + radius_ms / 1000)
        # Select neighbors by scene time and clocks only. Never select on GPU
        # duration, counter rate or the occurrence of a later switch.
        controls = [rows[j] for j in range(lo, hi) if i != j and
                    frequency_group(row, rows[j], tolerance_mhz) == "same_frequency"]
        if len(controls) < 4:
            skipped["insufficient_controls"] += 1
            continue
        peak = row[key] / 1e6
        pairs.append(dict(frame=row["frame"], controls=len(controls), peak_mfps=peak,
                          high=peak >= threshold_mfps, tail_switch_ms=row["tail_switch_ms"],
                          opaque_delta_ms=row["opaque_net_ms"] - statistics.median(
                              c["opaque_net_ms"] for c in controls),
                          gpu_delta_ms=row["gpu_ms"] - statistics.median(c["gpu_ms"] for c in controls)))

    def group(high):
        selected = [p for p in pairs if p["high"] == high]
        return dict(frames=len(selected), with_tail_switch=sum(p["tail_switch_ms"] > 0 for p in selected),
                    median_opaque_delta_ms=statistics.median(p["opaque_delta_ms"] for p in selected)
                    if selected else None,
                    median_gpu_delta_ms=statistics.median(p["gpu_delta_ms"] for p in selected)
                    if selected else None)

    return dict(threshold_mfps=threshold_mfps, radius_ms=radius_ms, tolerance_mhz=tolerance_mhz,
                skipped=skipped, at_or_above=group(True), below=group(False), pairs=pairs)


def switch_controls(rows, threshold_ms, radius_ms=150, tolerance_mhz=3):
    """Compare a frame with the nearest unswitched neighbors of a validated route.

    Only retain triplets whose full sampled clock range fits the tolerance.
    Also run this on clean frames to measure local variation without a switch.
    """
    if not all(math.isfinite(x) and x > 0 for x in (threshold_ms, radius_ms, tolerance_mhz)):
        raise ValueError("Expected positive finite switch threshold, radius and clock tolerance")
    result = dict(threshold_ms=threshold_ms, radius_ms=radius_ms, tolerance_mhz=tolerance_mhz,
                  eligible=0, switched=[], clean=[])
    parts = [split_times(r) for r in rows]
    times = [r["elapsed"] for r in rows]
    radius = radius_ms / 1000

    def compatible(a, b):
        return frequency_group(a, b, tolerance_mhz) == "same_frequency"

    for i, row in enumerate(rows):
        off = row["switch_min_ms"]
        upper = row["switch_max_ms"]
        # The same nanosecond interval can be summed in pieces or converted once.
        same = math.isclose(off, upper, rel_tol=0, abs_tol=1e-9)
        if not (0 <= upper <= row["gpu_ms"] + 0.001 and off >= 0) or (off > upper and not same):
            raise ValueError("Inconsistent switch time bounds")
        if not same or (off and off < threshold_ms):
            continue
        result["eligible"] += int(off > 0)
        lo = bisect_left(times, times[i] - radius)
        hi = bisect_right(times, times[i] + radius)

        def nearest(indices):
            return next((j for j in indices if rows[j]["switch_max_ms"] == 0
                         and compatible(row, rows[j])), None)

        left = nearest(range(i - 1, lo - 1, -1))
        right = nearest(range(i + 1, hi))
        if left is None or right is None or not compatible(rows[left], rows[right]):
            continue
        weight = (times[i] - times[left]) / (times[right] - times[left])
        baseline = (1 - weight) * rows[left]["gpu_ms"] + weight * rows[right]["gpu_ms"]
        delta = row["gpu_ms"] - baseline
        stages = {k: value - (1 - weight) * parts[left][k] - weight * parts[right][k]
                  for k, value in parts[i].items() if k != "observed_switch"}
        result["switched" if off else "clean"].append(dict(
            frame=row["frame"], before=rows[left]["frame"], after=rows[right]["frame"],
            gpu_delta_ms=delta, switch_ms=off, residual_delta_ms=delta - off, stage_delta_ms=stages))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--frames", type=int, help="Independent timing log. Omit for hardware counters with post processing.")
    parser.add_argument("--warmup", type=int, default=120)
    parser.add_argument("--window", nargs=2, type=float, required=True, metavar=("START", "STOP"))
    parser.add_argument("--radius-ms", type=float, default=270)
    parser.add_argument("--switch-ms", type=float, help="Compare switches at least this long with same-clock neighbors")
    parser.add_argument("--opaque-peak-mfps", type=float, help="Audit peak Opaque rates in million fragments/s")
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
    if args.opaque_peak_mfps is not None:
        if args.frames is not None:
            parser.error("--opaque-peak-mfps requires a counter capture")
        result["opaque_peaks"] = opaque_peaks(rows, args.opaque_peak_mfps, args.radius_ms)
    if args.switch_ms is not None:
        if args.frames is not None:
            parser.error("--switch-ms requires hardware counters and switch snapshots")
        result["switch_controls"] = switch_controls(rows, args.switch_ms)
    result.update(window=args.window, kind="counters" if args.frames is None else "timing")
    args.out.write_text(json.dumps(result, indent=2, allow_nan=False), encoding="utf8")
    print(result["kind"], len(rows), "frames,", result["tails"], "at or above GPU P95")


if __name__ == "__main__":
    main()
