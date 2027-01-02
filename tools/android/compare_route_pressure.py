"""Compare two QProfiler routes by mutual camera time, then by observed GPU clocks."""

import argparse
import csv
import itertools
import json
import math
import statistics
from bisect import bisect_left
from pathlib import Path

from gpu_layers import distribution
from qp_timeline import FREQ

TIMES = ("command_mhz", "gpu_ms", "switch_min_ms", "gpu_residual_ms", "other_residual_ms", "cmd_gap_ms",
         "Culling", "tile_net_ms", "opaque_net_ms", "alpha_net_ms", "lighting_net_ms",
         "grassBlades_net_ms", "grassSurface_net_ms", "tail_ms", "tail_switch_ms",
         "tail_net_ms", "AOPass_net_ms", "TAAResolvePass_net_ms")
METRICS = (FREQ, "% Vertex Fetch Stall", "% Shaders Busy", "% Shader ALU Capacity Utilized",
           "% Texture Fetch Stall", "% Texture Pipes Busy", "% Stalled on System Memory",
           "% Wave Context Occupancy", "Vertices Shaded / Second", "Pre-clipped Polygons/Second",
           "Fragments Shaded / Second", "Vertex Memory Read (Bytes/Second)",
           "Read Total (Bytes/sec)", "Write Total (Bytes/sec)")


def load_route(folder, start, stop):
    info = json.loads((folder / "route_info.json").read_text(encoding="utf8"))
    if info.get("kind") != "counters":
        raise ValueError("Expected counters from route_pressure.py")
    if not 0 <= start < stop <= 120:
        raise ValueError("Use a non-wrapping window within 0..120 seconds")
    with (folder / "route_frames.csv").open(encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        if not {"command_min_mhz", "command_max_mhz"} <= set(reader.fieldnames or []):
            raise ValueError("Regenerate route_frames.csv with command clock ranges")
        data = list(reader)
    if len(data) != info["frames"]:
        raise ValueError("Frame count differs from the counters report")
    rows, shaders = [], set()
    for record in data:
        row = {k: float(v) for k, v in record.items() if k not in ("vs", "fs") and v}
        row["frame"] = int(record["frame"])
        if not all(map(math.isfinite, row.values())) or abs(row["elapsed"] % 120 - row["phase"]) > 1e-6:
            raise ValueError("Invalid route clock or measurement")
        if start <= row["phase"] < stop:
            shaders.add((record.get("vs"), record.get("fs")))
            row["gpu_residual_ms"] = row["gpu_ms"] - row["switch_min_ms"]
            row["other_residual_ms"] = row["gpu_residual_ms"] - row["opaque_net_ms"]
            rows.append(row)
    if len({int(row["elapsed"] // 120) for row in rows}) > 1:
        raise ValueError("Select a window from a single lap")
    if rows and (len(shaders) != 1 or not all(next(iter(shaders)))):
        raise ValueError("Expected a single identified Opaque shader pair per route")
    return rows


def match_routes(left, right, lag_ms):
    """Pair only reciprocal nearest times, breaking exact ties toward the earlier frame."""
    if not math.isfinite(lag_ms) or lag_ms < 0:
        raise ValueError("Invalid scene time tolerance")
    for rows in (left, right):
        if not rows or any(a["phase"] >= b["phase"] or a["frame"] >= b["frame"]
                           for a, b in zip(rows, rows[1:])):
            raise ValueError("Need nonempty, strictly ordered frame and scene clocks")

    def nearest(source, target):
        phases = [row["phase"] for row in target]
        for row in source:
            t = row["phase"]
            i = bisect_left(phases, t)
            if i and (i == len(phases) or t - phases[i - 1] <= phases[i] - t):
                i -= 1
            yield i if abs(t - phases[i]) * 1000 <= lag_ms else None

    backward = list(nearest(right, left))
    return [(left[i], right[j]) for i, j in enumerate(nearest(left, right))
            if j is not None and backward[j] == i]


def frequency_group(a, b, tolerance):
    for row in (a, b):
        if row["samples"] < 2:
            return "unclassified"
        lo, hi = row["command_min_mhz"], row["command_max_mhz"]
        if not 0 < lo <= row["command_mhz"] <= hi or hi - lo > tolerance:
            return "unclassified"
    if (max(a["command_max_mhz"], b["command_max_mhz"])
            - min(a["command_min_mhz"], b["command_min_mhz"])) <= tolerance:
        return "same_frequency"
    if b["command_max_mhz"] < a["command_min_mhz"] - tolerance:
        return "lower_frequency"
    if b["command_min_mhz"] > a["command_max_mhz"] + tolerance:
        return "higher_frequency"
    return "unclassified"


def summary(pairs, fields):
    metrics = {}
    for key in fields:
        values = [(a[key], b[key]) for a, b in pairs if key in a and key in b]
        if not values:
            continue
        deltas = [b - a for a, b in values]
        metrics[key] = dict(n=len(values), baseline_mean=statistics.mean(a for a, _ in values),
                            candidate_mean=statistics.mean(b for _, b in values),
                            mean_delta=statistics.mean(deltas), median_delta=statistics.median(deltas),
                            decreases=sum(d < 0 for d in deltas))
    return dict(frames=len(pairs), metrics=metrics)


def tail_budget(groups):
    """Account for changes in matched P95/P99 without adding stage percentiles.

    Replace entire pairs by clock group, averaging the marginal change over
    all group orders (Shapley values). Only observed frame times enter a rank.
    Groups describe the two measurements, not the causal effect of DVFS.
    """
    times = {name: [(a["gpu_ms"], b["gpu_ms"]) for a, b in pairs]
             for name, pairs in groups.items()}
    if any(not math.isfinite(x) or x < 0 for values in times.values() for pair in values for x in pair):
        raise ValueError("Invalid GPU frame time")
    names = tuple(name for name, pairs in times.items() if pairs)
    ranks = {}
    for size in range(len(names) + 1):
        for subset in itertools.combinations(names, size):
            ranks[frozenset(subset)] = distribution(
                b if name in subset else a for name in names for a, b in times[name])
    before, after = ranks[frozenset()], ranks[frozenset(names)]
    report = {"groups": []}
    for rank in ("p95", "p99"):
        report[f"baseline_{rank}_ms"] = before[rank]
        report[f"candidate_{rank}_ms"] = after[rank]
        report[f"delta_{rank}_ms"] = after[rank] - before[rank]
    for name, values in times.items():
        row = dict(frequency_group=name, frames=len(values))
        flags = [(a >= before["p95"], b >= after["p95"]) for a, b in values]
        row.update(baseline_tail=sum(a for a, _ in flags), candidate_tail=sum(b for _, b in flags),
                   entered_tail=sum(b and not a for a, b in flags), left_tail=sum(a and not b for a, b in flags))
        if values:
            row["baseline_p95_ms"] = distribution(a for a, _ in values)["p95"]
            row["candidate_p95_ms"] = distribution(b for _, b in values)["p95"]
        for rank in ("p95", "p99"):
            # In a random group ordering, a specific set of k predecessors
            # occurs with probability 1 / (n * choose(n - 1, k)).
            row[f"{rank}_contribution_ms"] = math.fsum(
                (ranks[subset | {name}][rank] - current[rank])
                / (len(names) * math.comb(len(names) - 1, len(subset)))
                for subset, current in ranks.items() if name not in subset
            ) if values else 0.
        report["groups"].append(row)
    return report


def compare(pairs, tolerance):
    pairs = list(pairs)
    if not pairs or not math.isfinite(tolerance) or tolerance < 0:
        raise ValueError("Need matched frames and a nonnegative frequency tolerance")
    rows, counters = [], []
    groups = {k: [] for k in ("same_frequency", "lower_frequency", "higher_frequency", "unclassified")}
    for a, b in pairs:
        group = frequency_group(a, b, tolerance)
        groups[group].append((a, b))
        equal = group == "same_frequency"
        local = equal and all(r["opaque_switch_ms"] == 0 and r["opaque_samples"] > 0 and FREQ in r
                              for r in (a, b))
        if local:
            counters.append((a, b))
        record = dict(baseline_frame=a["frame"], candidate_frame=b["frame"],
                      baseline_phase=a["phase"], candidate_phase=b["phase"],
                      lag_ms=1000 * (b["phase"] - a["phase"]),
                      baseline_mhz=a.get("command_mhz"), candidate_mhz=b.get("command_mhz"),
                      frequency_group=group, same_frequency=int(equal), opaque_counters=int(local))
        for key in TIMES:
            if key in a and key in b:
                record["delta_" + key] = b[key] - a[key]
        rows.append(record)
    report = {k: summary(values, TIMES) for k, values in groups.items()}
    report.update(matched=summary(pairs, TIMES), opaque_counters=summary(counters, (*TIMES, *METRICS)))
    tail = report["tail"] = tail_budget(groups)
    for row, (a, b) in zip(rows, pairs, strict=True):
        row.update(baseline_gpu_ms=a["gpu_ms"], candidate_gpu_ms=b["gpu_ms"],
                   baseline_tail=int(a["gpu_ms"] >= tail["baseline_p95_ms"]),
                   candidate_tail=int(b["gpu_ms"] >= tail["candidate_p95_ms"]))
    return rows, report


def scene_seconds(pairs, rows, start, stop):
    """Bin once by baseline camera time. Never rematch across second boundaries."""
    bins = {s: [] for s in range(math.floor(start), math.ceil(stop))}
    for pair, row in zip(pairs, rows, strict=True):
        if (pair[0]["frame"], pair[1]["frame"]) != (row["baseline_frame"], row["candidate_frame"]):
            raise ValueError("Scene comparison rows are out of order")
        bins[math.floor(pair[0]["phase"])].append((pair, row))
    result = []
    for second, entries in bins.items():
        same = [pair for pair, row in entries if row["same_frequency"]]
        counters = [pair for pair, row in entries if row["opaque_counters"]]
        record = dict(second=second, matched=len(entries), same_frequency=len(same),
                      opaque_counters=len(counters))
        for name, metric in summary(same, TIMES)["metrics"].items():
            record["same_delta_" + name] = metric["mean_delta"]
        # A missing hardware reading is not a zero. Use only paired readings for
        # each metric and expose how much coverage survives the clock filter.
        for name, metric in summary(counters, METRICS)["metrics"].items():
            record["n_" + name] = metric["n"]
            record["baseline_" + name] = metric["baseline_mean"]
            record["candidate_" + name] = metric["candidate_mean"]
        result.append(record)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--window", nargs=2, required=True, type=float, metavar=("START", "STOP"))
    parser.add_argument("--lag-ms", type=float, default=1000 / 120)
    parser.add_argument("--spread-mhz", type=float, default=3)
    args = parser.parse_args()
    a, b = (load_route(folder, *args.window) for folder in (args.baseline, args.candidate))
    pairs = match_routes(a, b, args.lag_ms)
    rows, report = compare(pairs, args.spread_mhz)
    seconds = scene_seconds(pairs, rows, *args.window)
    report.update(window=args.window, lag_ms=args.lag_ms, spread_mhz=args.spread_mhz,
                  baseline_frames=len(a), candidate_frames=len(b),
                  baseline=str(args.baseline), candidate=str(args.candidate))
    args.out.mkdir(parents=True, exist_ok=True)
    for name, records in (("pairs.csv", rows), ("seconds.csv", seconds),
                          ("tail.csv", report["tail"]["groups"])):
        keys = list(dict.fromkeys(k for row in records for k in row))
        with (args.out / name).open("w", encoding="utf8", newline="") as dest:
            writer = csv.DictWriter(dest, keys)
            writer.writeheader()
            writer.writerows(records)
    (args.out / "comparison.json").write_text(json.dumps(report, indent=2, allow_nan=False), encoding="utf8")
    for k in ("matched", "same_frequency", "lower_frequency", "higher_frequency", "unclassified", "opaque_counters"):
        print(k, report[k]["frames"])


if __name__ == "__main__":
    main()
