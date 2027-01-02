"""Correlate Turnip switches with SurfaceFlinger RenderEngine submissions and fences."""

import argparse
import csv
import io
import json
import math
import subprocess
from bisect import bisect_left, bisect_right
from collections import Counter, defaultdict
from pathlib import Path

import wsi_timing
from compare_route_pressure import frequency_group, load_route
from gpu_layers import distribution
from opaque_probe import extract
from qp_timeline import Snapshots, clock_window, identify, read_samples


def query(executable, trace, sql):
    args = [str(executable), "query", "--format", "csv", "--max-rows", "0", str(trace), sql]
    output = subprocess.check_output(args, timeout=120)
    return list(csv.DictReader(io.StringIO(output.decode("utf-8-sig"))))


def surface_events(executable, trace):
    records = query(executable, trace, """
        SELECT ts, dur, track_id, name FROM slice
        WHERE name GLOB 'drawLayersInternal*' OR name GLOB 'Trace RE Completion fence *'
           OR name GLOB 'waiting for RE Completion *' OR name='flush'
           OR name GLOB 'DrawLayer: com.opticks.turnip/*' OR name='Submit(sync=false)'
           OR name GLOB 'Layername: com.opticks.turnip/*'
           OR name GLOB 'DrawLayer: SurfaceView[[]com.opticks.turnip/*](BLAST)#*'
           OR name GLOB 'Layername: SurfaceView[[]com.opticks.turnip/*](BLAST)#*'
        ORDER BY ts, id""")
    return [(int(r["ts"]), int(r["dur"]), int(r["track_id"]), r["name"]) for r in records]


def is_scene(name, prefix):
    return name.startswith(prefix + "SurfaceView[com.opticks.turnip/") and "](BLAST)#" in name


def frame_markers(events):
    """A SurfaceView feeds new frames while its containing window can stay static."""
    surface = [ts for ts, _, _, name in events if is_scene(name, "Layername: ")]
    return surface or [ts for ts, _, _, name in events if name.startswith("Layername: com.opticks.turnip/")]


def composition_windows(events):
    """Pair a RenderEngine submit with one completion fence, never a neighboring task."""
    fences = defaultdict(list)
    for ts, dur, _, name in events:
        if dur > 0 and name.startswith("waiting for RE Completion "):
            fences[name.split()[-1]].append(ts + dur)
    active = {}
    windows = []
    for ts, dur, track, name in events:
        if name.startswith("drawLayersInternal"):
            active[track] = dict(end=ts + dur, kind="region" if "RegionSampling" in name else "display")
            continue
        draw = active.get(track)
        if not draw or ts >= draw["end"]:
            continue
        if name.startswith("DrawLayer: com.opticks.turnip/") or is_scene(name, "DrawLayer: "):
            layer = "surface" if is_scene(name, "DrawLayer: ") else "window"
            draw["app"] = layer if draw.get("app", layer) == layer else "both"
        elif name == "flush":
            draw["flush"] = ts
            draw.pop("submit", None)
        elif name == "Submit(sync=false)" and "flush" in draw:
            draw["submit"] = ts
        elif name.startswith("Trace RE Completion fence ") and draw.get("app") and "submit" in draw:
            ends = fences[name.split()[-1]]
            if len(ends) == 1 and ts < ends[0]:
                windows.append((draw["submit"], ends[0], draw["kind"], draw["app"]))
            del active[track]
    return windows


def app_windows(events):
    return [(start, end, kind) for start, end, kind, _ in composition_windows(events)]


def classify(start, end, windows, guard):
    """Require the whole switch plus clock uncertainty inside a single fence window."""
    labels = [kind for a, b, kind in windows if a + guard <= start and end <= b - guard]
    if len(labels) > 1:
        return "ambiguous"
    return labels[0] if labels else "unmatched"


def match_switches(events, windows, guard):
    controls = dict(aligned=0, minus8=-8_000_000, plus8=8_000_000)
    rows = []
    for frame, start, end in events:
        cases = {k: classify(start + dt, end + dt, windows, guard) for k, dt in controls.items()}
        rows.append(dict(frame=frame, away_ns=start, back_ns=end, duration_ms=(end - start) / 1e6, **cases))
    return rows


def timestamped_switches(rows, commands, pairs, epoch, start, stop):
    """Use whole commands from the overlap of the Perfetto and QProfiler captures."""
    invalid = set(epoch["unanchored_frame_ids"]) | set(epoch["snapshot_rejected_frames"])
    offset = epoch["offset_ns"]
    pairs = sorted(pairs)
    result = []
    for row in rows:
        frame = row["frame"]
        if frame in invalid or not epoch["first"] <= frame <= epoch["last"]:
            continue
        lo, hi = commands[frame - 1]
        if start <= lo + offset and hi + offset <= stop:
            for i in range(bisect_left(pairs, (lo,)), len(pairs)):
                a, b = pairs[i]
                if a >= hi:
                    break
                if a < b <= hi:
                    result.append((frame, a + offset, b + offset))
    return result


def tail_controls(rows, matches, radius_ms):
    """Pair P95 frames with nearby non-tail frames before looking at switch labels."""
    if not math.isfinite(radius_ms) or radius_ms <= 0 or not rows:
        raise ValueError("Need frames and a positive finite radius")
    times = [r["phase"] for r in rows]
    if (any(a >= b for a, b in zip(times, times[1:])) or
            any(not math.isfinite(r["gpu_ms"]) or r["gpu_ms"] <= 0 for r in rows)):
        raise ValueError("Expected ordered route times and positive GPU durations")
    threshold = distribution(r["gpu_ms"] for r in rows)["p95"]
    tails = [i for i, r in enumerate(rows) if r["gpu_ms"] >= threshold]
    candidates = []
    for i in tails:
        begin = bisect_left(times, times[i] - radius_ms / 1000)
        end = bisect_right(times, times[i] + radius_ms / 1000)
        for j in range(begin, end):
            if rows[j]["gpu_ms"] < threshold and frequency_group(rows[i], rows[j], 3) == "same_frequency":
                candidates.append((abs(times[i] - times[j]), i, j))

    # Compare the same complete intervals under each shifted clock. Count
    # unmatched and ambiguous windows once in the original time line.
    durations = defaultdict(Counter)
    for event in matches:
        d = durations[event["frame"]]
        d[event["aligned"]] += event["duration_ms"]
        for shift in ("minus8", "plus8"):
            if event[shift] == "region":
                d["region_" + shift] += event["duration_ms"]
    fields = ("region", "display", "unmatched", "ambiguous", "region_minus8", "region_plus8")
    pairs, used, total, hits = [], set(), Counter(), [0, 0]
    for _, i, j in sorted(candidates):
        if i in used or j in used:
            continue
        used.update((i, j))
        pairs.append([rows[i]["frame"], rows[j]["frame"]])
        for side, row in enumerate((rows[i], rows[j])):
            d = durations[row["frame"]]
            observed = row["switch_min_ms"]
            if abs(observed - sum(d[k] for k in fields[:4])) > 1e-5:
                raise ValueError("Matched switch durations disagree with the route")
            hits[side] += int(d["region"] > 0)
            values = dict(gpu=row["gpu_ms"], switch=observed, residual=row["gpu_ms"] - observed,
                          **{k: d[k] for k in fields})
            if side:
                total.subtract(values)
            else:
                total.update(values)
    return dict(p95_ms=threshold, radius_ms=radius_ms, tails=len(tails), pairs=pairs, region_hits=hits,
                mean_delta_ms={k: value / len(pairs) for k, value in total.items()})


def correlate(folder, processor, start, stop, *, tail_radius_ms=None, wsi_csv=None):
    rows = load_route(folder, start, stop)
    info = json.loads((folder / "route_info.json").read_text(encoding="utf8"))
    epochs = info["epochs"]
    if len(epochs) != 1 or not rows:
        raise ValueError("Select a nonempty route in a single continuous clock epoch")
    epoch = epochs[0]
    samples = read_samples(folder / "qp.csv")
    selected = samples[epoch["first_read"]:epoch["last_read"] + 1]
    offset, submissions, uncertainty = clock_window((folder / "log.txt").read_text(encoding="utf8"), selected)
    if offset != epoch["offset_ns"]:
        raise ValueError("Inconsistent route and submission clocks")
    commands = []
    snapshots = Snapshots()
    extract(folder / "trace.txt", command_windows=commands, on_event=snapshots.observe)
    first, stop_index, matched, _ = identify(commands, submissions)
    missing = [i + 1 for i in range(first, stop_index) if i not in matched]
    if ((first + 1, stop_index) != (epoch["first"], epoch["last"])
            or missing != epoch["unanchored_frame_ids"] or len(snapshots.frames) != len(commands)):
        raise ValueError("Trace command IDs do not match the route")
    pairs, rejected = snapshots.intervals(epoch["first"] - 1, epoch["last"])
    if sorted(i + 1 for i in rejected) != sorted(epoch["snapshot_rejected_frames"]):
        raise ValueError("Trace snapshot IDs do not match the route")
    trace = folder / "trace.pftrace"
    events = surface_events(processor, trace)
    layer = frame_markers(events)
    if len(layer) < 2:
        raise ValueError("No overlapping Opticks graphics layer markers")
    # Both time-shifted controls need the same Perfetto coverage as the real event.
    lo = max(layer[0] + 8_000_000, commands[rows[0]["frame"] - 1][0] + offset)
    hi = min(layer[-1] - 8_000_000, commands[rows[-1]["frame"] - 1][1] + offset)
    if hi <= lo or any(not epoch["first"] <= r["frame"] <= epoch["last"] for r in rows):
        raise ValueError("No common time span")
    covered = [r for r in rows if lo <= commands[r["frame"] - 1][0] + offset
               and commands[r["frame"] - 1][1] + offset <= hi]
    if not covered:
        raise ValueError("No complete commands within trace")
    composition = composition_windows(events)
    windows = [(a, b, kind) for a, b, kind, _ in composition]
    switches = timestamped_switches(covered, commands, pairs, epoch, lo, hi)
    guard = uncertainty + epoch["guard_ns"]
    matches = match_switches(switches, windows, guard)
    # A later switch can overwrite both timestamps before the pass-end snapshot.
    # Compare whole pairs in the same epoch, including repeated snapshots from
    # neighboring frames. These are a subset of the measured intervals.
    pass_pairs, _ = snapshots.intervals(first, stop_index, include_draws=False)
    for row in matches:
        pair = (row["away_ns"] - offset, row["back_ns"] - offset)
        row["draw_only"] = pair not in pass_pairs
    extra = [row for row in matches if row["draw_only"]]
    count = Counter(k for a, _, k in windows if lo <= a < hi)
    summary = dict(window=[start, stop], frames=len(covered), boot_ns=[lo, hi], guard_ns=guard,
                   layers=Counter(f"{k}_{source}" for a, _, k, source in composition if lo <= a < hi),
                   windows=count, switches=len(matches), observed_ms=sum(r["duration_ms"] for r in matches),
                   draw_only=Counter(r["aligned"] for r in extra),
                   draw_only_ms=sum(r["duration_ms"] for r in extra),
                   route_min_ms=sum(r["switch_min_ms"] for r in covered))
    summary["region_draws"] = sum(lo <= ts < hi and name.startswith("drawLayersInternal")
                                  and "RegionSampling" in name for ts, _, _, name in events)
    display = query(processor, trace, f"""
        SELECT gpu_composition, count(*) AS frames FROM actual_frame_timeline_slice
        WHERE surface_frame_token IS NULL AND ts >= {int(lo)} AND ts < {int(hi)}
        GROUP BY gpu_composition""")
    summary["display_frames_by_gpu_composition"] = {r["gpu_composition"]: int(r["frames"]) for r in display}
    summary["trace_issues"] = query(processor, trace, """
        SELECT name, idx, value, severity FROM stats
        WHERE severity IN ('error', 'data_loss') AND value > 0 ORDER BY name, idx""")
    for key in ("aligned", "minus8", "plus8"):
        summary[key] = Counter(r[key] for r in matches)
    if tail_radius_ms is not None:
        summary["tail_controls"] = tail_controls(covered, matches, tail_radius_ms)
    if wsi_csv is not None:
        text = (folder / "frame.log").read_text(encoding="utf8")
        summary["wsi_frames"] = wsi_timing.export(wsi_csv, covered, commands, offset, text,
                                                  lambda sql: query(processor, trace, sql))
    return summary, matches


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--processor", required=True, type=Path, help="Perfetto trace_processor_shell")
    parser.add_argument("--window", nargs=2, type=float, required=True)
    parser.add_argument("--tail-radius-ms", type=float, help="Pair P95 frames with nearby same-clock controls")
    parser.add_argument("--wsi-csv", type=Path, help="Join NativeActivity acquire, submit, GPU and display intervals")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    summary, rows = correlate(args.folder, args.processor, *args.window, tail_radius_ms=args.tail_radius_ms,
                              wsi_csv=args.wsi_csv)
    text = json.dumps(dict(summary=summary, matches=rows), indent=2, allow_nan=False)
    args.out.write_text(text, encoding="utf8")
    print(json.dumps(summary))


if __name__ == "__main__":
    main()
