"""Analyze moving M60 captures by the scene clock, keeping each capture independent."""
import argparse
import csv
import json
import math
import re
import statistics
from collections import defaultdict
from pathlib import Path

import gpu_layers
import qp_timeline
import tile_route
from opaque_probe import command_breakdown, extract, slowest_frames


def scene_rows(text, ids):
    """Use the actual playback clock, including warmup and missed vsyncs."""
    rows = {i: dict(frame=i) for i in ids}
    if not rows:
        raise ValueError("No selected frames")
    # A live file can end with an unfinished line after the selected frames.
    previous = -1
    last_frame = -1
    for key, value in re.findall(r"^route_clock (\d+) (\S+)$", text, re.M):
        frame = int(key)
        if frame not in rows:
            continue
        elapsed = float(value)
        if not math.isfinite(elapsed) or elapsed < 0 or elapsed <= previous or frame <= last_frame:
            raise ValueError(f"Invalid route clock at frame {frame}")
        previous = elapsed
        last_frame = frame
        rows[frame].update(elapsed=elapsed, phase=elapsed % 120, second=int(elapsed % 120))
    for key, field, value in re.findall(r"^pass_gpu\t(\d+)\t([^\t\n]+)\t([\d.]+)$", text, re.M):
        if int(key) in rows:
            row = rows[int(key)]
            if field in row:
                raise ValueError(f"Duplicate pass {field} at frame {key}")
            row[field] = float(value)
    for frame, row in rows.items():
        if "phase" not in row or "TileDeferred" not in row:
            raise ValueError(f"Missing scene clock or TileDeferred at frame {frame}")
    return rows


def independent(folder, frames, warmup):
    """A normal timing run or a separate pipeline statistics run."""
    if any((folder / name).exists() for name in ("trace.txt", "qp.csv", "isa.tar")):
        raise ValueError("Instrumented run cannot be used for independent timing")
    path = folder / "frame.log"
    text = path.read_text(encoding="utf8")
    if "clock_submit " in text or "clock_complete " in text:
        raise ValueError("Clock diagnostics cannot be used for independent timing")
    return decode_frames(path, text, frames, warmup)


def decode_frames(path, text, frames, warmup):
    if frames <= 0 or warmup < 0:
        raise ValueError("Invalid frame window")
    l2, l4 = gpu_layers.frame_stats(path, warmup, frames)
    if "pipeline_statistics=" not in text:
        raise ValueError("Missing statistics configuration")
    rows = scene_rows(text, range(warmup + 1, warmup + frames + 1))
    for key, value in re.findall(r"frame_id=(\d+) gpu_span_ms=([\d.]+)", text):
        if int(key) in rows:
            rows[int(key)]["gpu_ms"] = float(value)
    present = {int(i): int(ns) for i, ns in re.findall(r"present_id=(\d+) actual_ns=(\d+)", text) if int(ns)}
    for i, row in rows.items():
        if i in present and i - 1 in present:
            row["present_ms"] = (present[i] - present[i - 1]) / 1e6
    seen = set()
    for i, scope, counts in gpu_layers.workload_rows(text):
        if i in rows and scope == "OpaqueMDI":
            if i in seen:
                raise ValueError("Duplicate Opaque workload")
            seen.add(i)
            rows[i].update(counts)
    period = l2["period"]
    expected = {i for i in rows if period and i % period == 17 % period}
    if l2["read_errors"] or seen != expected or (period and not l2["enabled"]):
        raise ValueError("Incomplete pipeline statistics")
    return list(rows.values()), dict(kind="workload" if period else "timing", L2=l2, L4=l4)


def annotate_command(row, samples):
    """Track observed frequency spread over the command, separately from Opaque."""
    if not samples:
        return
    values = [s[qp_timeline.FREQ] for s in samples]
    if not all(math.isfinite(v) and v >= 0 for v in values):
        raise ValueError("Invalid command frequency")
    lo, hi = min(values), max(values)
    row.update(command_min_mhz=lo, command_max_mhz=hi, command_spread_mhz=hi - lo)


def annotate_tile(row, bounds_ns, overlap):
    """Raw, observed switch and residual durations share the same event boundaries."""
    parts = tile_route.segments(bounds_ns, overlap)
    if abs(parts["opaque_ms"] - row["opaque_net_ms"]) > 1e-6:
        raise ValueError("Opaque timestamp mismatch")
    for key in tile_route.LATE:
        if key == "opaque":
            continue
        net = parts[key + "_ms"]
        off = parts[key + "_switch_ms"]
        row[key + "_net_ms"] = net
        row[key + "_switch_ms"] = off
        row[key + "_ms"] = net + off
    row["tile_switch_ms"] = overlap(bounds_ns[0], bounds_ns[-1]) / 1e6
    row["tile_net_ms"] = (bounds_ns[-1] - bounds_ns[0]) / 1e6 - row["tile_switch_ms"]


def annotate_opaque(row, samples):
    """Preserve short rate spikes alongside the usual frame-weighted medians."""
    local = [s for s in samples if s["opaque"]]
    if not local or row["opaque_switch_ms"] != 0:
        return
    freq = [s[qp_timeline.FREQ] for s in local]
    row["spread_mhz"] = max(freq) - min(freq)
    for key in local[0]:
        if key not in {"sample", "frame", "mode", "opaque", "earliest_ns", "latest_ns"}:
            row[key] = statistics.median(s[key] for s in local)
    rate = "Fragments Shaded / Second"
    if rate in local[0]:
        row["opaque_peak_fragments_per_second"] = max(s[rate] for s in local)


def counters(folder, entries, ranges, *, post=False, direct_post=False):
    """Frame-weighted Opaque samples plus tile splits in the same clock epoch."""
    tiles = tile_route.TileMarkers(entries)
    gaps = tile_route.CommandGaps(tiles)
    snapshots = qp_timeline.Snapshots()

    def observe(stamp, event, args):
        tiles.observe(stamp, event, args)
        gaps.observe(stamp, event, args)
        snapshots.observe(stamp, event, args)

    draws, commands = [], []
    scenes, _, _ = extract(folder / "trace.txt", draw_windows=draws, command_windows=commands, on_event=observe)
    text = (folder / "frame.log").read_text(encoding="utf8")
    frames, epochs, last = [], [], -1
    for bounds in ranges or [None]:
        section, samples, info = qp_timeline.align(folder, entries, read_range=bounds)
        first, stop = info["first"] - 1, info["last"]
        if info["first_read"] < last or (epochs and first < epochs[-1]["last"]):
            raise ValueError("Overlapping or unordered clock sections")
        last = info["last_read"]
        epochs.append(info)
        overlap, _ = snapshots.overlap(first, stop)
        by_frame = defaultdict(list)
        for sample in samples:
            by_frame[sample["frame"]].append(sample)
        if not section:
            raise ValueError("No matched frames")
        indices = [r["frame"] - 1 for r in section]
        selected = [commands[i] for i in indices]
        extended, timers = [], []
        slow = {r["frame"] for r in slowest_frames(section)}
        for row in section:
            i = row["frame"] - 1
            if not tiles.frames[i] or tiles.frames[i][1] or not draws[i]:
                raise ValueError(f"Expected a matching Opaque-first tile at frame {i + 1}")
            prefix = tiles.frames[i][0]
            bounds_ns = (*prefix, *(stamp for pair in draws[i] for stamp in pair), scenes[i][-1])
            annotate_tile(row, bounds_ns, overlap)
            extended.append((prefix[0], *scenes[i][1:]))
            timers.append(dict(frame=i + 1, gpu_ms=row["gpu_ms"], switch_ms=row["tile_switch_ms"],
                               slow=int(i + 1 in slow)))
            command = by_frame[i + 1]
            annotate_command(row, command)
            annotate_opaque(row, command)
            frames.append(row)
        spans = [gaps.frames[i] for i in indices]
        gaps.summarize_spans(timers, selected, spans, overlap)
        if post or direct_post:
            tile_route.post_timings(section, spans, text, overlap, direct=direct_post)
        observed = command_breakdown(selected, extended, timers, overlap)["rows"]
        for row, timer, switches in zip(section, timers, observed, strict=True):
            row.update(cmd_gap_ms=timer["cmd_gap_ms"], cmd_gap_switch_ms=timer["cmd_gap_switch_ms"],
                       switch_min_ms=switches["lower_ms"], switch_max_ms=switches["upper_ms"])
    route = scene_rows(text, (r["frame"] for r in frames))
    for row in frames:
        row.update(route[row["frame"]])
    return frames, dict(kind="counters", epochs=epochs, post=post or direct_post, direct_post=direct_post)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--isa", type=Path, help="QProfiler run with matching raw/index.tsv")
    source.add_argument("--frames", type=int, help="Independent timing or workload run")
    parser.add_argument("--warmup", default=120, type=int)
    tile_route.post_options(parser)
    parser.add_argument("--reads", type=int, nargs=2, action="append", metavar=("BASELINE", "END"),
                        help="Inclusive read indices in one continuous epoch. Repeat for disjoint intervals.")
    args = parser.parse_args()
    if args.isa:
        isa = gpu_layers.compile_stats(args.isa)
        if isa["errors"]:
            parser.error("Incomplete shader export")
        rows, report = counters(args.folder, isa["executables"], args.reads, post=args.post,
                                direct_post=args.direct_post)
    else:
        if args.reads:
            parser.error("--reads requires --isa")
        if args.post or args.direct_post:
            parser.error("Post-processing checks require --isa")
        rows, report = independent(args.folder, args.frames, args.warmup)
    keys = list(dict.fromkeys(key for row in rows for key in row))
    with (args.folder / "route_frames.csv").open("w", encoding="utf8", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=keys)
        writer.writeheader()
        writer.writerows(rows)
    report["frames"] = len(rows)
    (args.folder / "route_info.json").write_text(json.dumps(report, indent=2), encoding="utf8")
    print(report["kind"], len(rows), "frames from", rows[0]["elapsed"], "to", rows[-1]["elapsed"])


if __name__ == "__main__":
    main()
