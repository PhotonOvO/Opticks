"""Align QProfiler read intervals with an M60 SYSMEM switch trace on the device boot clock."""
import argparse
import csv
import json
import math
import re
import statistics
from bisect import bisect_right
from collections import Counter, defaultdict
from pathlib import Path

import gpu_layers
from opaque_probe import SWEEPS, draw_switch, extract, geometry_stats, sweep_slots, switch_overlap

FREQ = "GPU Average Frequency"
SAMPLE_METADATA = frozenset(("sample", "frame", "mode", "opaque", "earliest_ns", "latest_ns",
                             "opaque_center", "opaque_span"))
CLOCK = re.compile(r"P1clock (\d+) (\d+) (\d+) (\d+) (-?\d+)")
SNAP = re.compile(r"p0Away=(\d+), p0Back=(\d+), p0Now=(\d+)")
# Allow for the KGSL submission and retirement packets around each command.
MAX_EDGE_NS = 100_000


def ns(ticks):
    return int(ticks) * 1_000_000_000 // 19_200_000


def read_samples(path):
    with path.open(encoding="utf-8-sig", newline="") as source:
        rows = csv.reader(source)
        header = next(rows, [])
        if (header[:2] != ["before_ns", "after_ns"] or FREQ not in header or
                SAMPLE_METADATA.intersection(header[2:]) or
                len(header) != len(set(header)) or "" in header):
            raise ValueError("Invalid counter header")
        names = header[2:]
        data = []
        for before, after, *values in rows:
            begin, end = int(before), int(after)
            metrics = dict(zip(names, map(float, values), strict=True))
            if (not all(map(math.isfinite, metrics.values())) or metrics[FREQ] < 0 or
                    begin <= 0 or end < begin or (data and begin <= data[-1][1])):
                raise ValueError("Invalid counter sample")
            data.append((begin, end, metrics))
        if len(data) < 2:
            raise ValueError("Need a baseline read and at least one interval")
        return data


def clock_window(log, samples):
    """Select one uninterrupted counter epoch. Startup and profiler attach can reset GPU ticks."""
    groups = []
    for boot, queued, submitted, retired, drift in CLOCK.findall(log):
        q, s, e = map(ns, (queued, submitted, retired))
        offset = int(boot) - q
        if not 0 < q <= s <= e or abs(int(drift)) >= MAX_EDGE_NS:
            raise ValueError("Invalid KGSL timestamp")
        if not groups or abs(offset - groups[-1][-1][0]) > MAX_EDGE_NS or s <= groups[-1][-1][1]:
            groups.append([])
        groups[-1].append((offset, s, e))
    start, stop = samples[0][0], samples[-1][1]
    # Ignore only the two partial edge frames, never bridge a reset.
    matches = []
    for group in groups:
        offset = int(statistics.median(x[0] for x in group))
        if group[0][1] + offset <= start + 25_000_000 and group[-1][2] + offset >= stop - 25_000_000:
            covered = [(s, e) for _, s, e in group if start <= s + offset <= e + offset <= stop]
            if len(covered) >= 2:
                uncertainty = max(abs(o - offset) for o, _, _ in group)
                if uncertainty > MAX_EDGE_NS:
                    raise ValueError("Unstable boot clock mapping")
                matches.append((offset, covered, uncertainty))
    if len(matches) != 1:
        raise ValueError("Counters must match one uninterrupted KGSL clock epoch")
    return matches[0]


def identify(commands, windows):
    """Check both ends of *every* command instead of assuming frame IDs equal submit ordinals."""
    def error(command, window):
        if not command or not window[0] <= command[0] < command[1] <= window[1]:
            return math.inf
        return max(command[0] - window[0], window[1] - command[1])

    # KGSL may omit an individual log record when the wall-clock check fails.
    # Keep the trace ordinals but exclude unanchored commands from all results.
    matches = []
    for index in range(len(commands) - len(windows) + 1):
        if error(commands[index], windows[0]) > MAX_EDGE_NS:
            continue
        cursor, worst, matched = index, 0, set()
        for ordinal, window in enumerate(windows):
            while cursor < len(commands) and commands[cursor] and commands[cursor][1] <= window[0]:
                cursor += 1
            if cursor >= len(commands):
                break
            edge = error(commands[cursor], window)
            if edge > MAX_EDGE_NS:
                # The GPU can switch out after end_cmd_buffer and before KGSL
                # retirement. Discard that whole frame only when both adjacent
                # submissions match and this window encloses just this command.
                if not (math.isfinite(edge) and commands[cursor][0] - window[0] <= MAX_EDGE_NS
                        and cursor - 1 in matched and cursor + 1 < len(commands)
                        and ordinal + 1 < len(windows)
                        and windows[ordinal - 1][1] <= window[0]
                        and window[1] <= windows[ordinal + 1][0]
                        and error(commands[cursor + 1], windows[ordinal + 1]) <= MAX_EDGE_NS):
                    break
                cursor += 1
                continue
            worst = max(worst, edge)
            matched.add(cursor)
            cursor += 1
        else:
            matches.append((index, cursor, matched, worst))
    if len(matches) != 1:
        raise ValueError("No unique KGSL command match")
    return matches[0]


class Snapshots:
    """Keep switch pairs separate across resets, including identical numeric tick ranges."""

    def __init__(self):
        self.frames = []
        self.draws = []
        self.draw_pairs = set()
        self.active = None

    def observe(self, stamp, event, args):
        if event == "start_cmd_buffer":
            self.active = []
            self.draw_pairs = set()
        elif event == "start_render_pass" and "attachment_count=6," in args:
            self.frames.append(self.active)
            self.draws.append(self.draw_pairs)
        elif event == "end_draw" and self.active is not None and "p0Away=" in args:
            if pair := draw_switch(stamp, args):
                self.draw_pairs.add(pair)
        elif event == "end_render_pass" and self.active is not None:
            match = SNAP.search(args)
            if match:
                away, back, now = map(ns, match.groups())
                self.active.append((away, back if back <= now else 0, abs(now - stamp)))
        elif event == "end_cmd_buffer":
            self.active = None

    def intervals(self, first, stop, *, include_draws=True):
        frames = self.frames[first:stop]
        if len(frames) != stop - first or not all(frames):
            raise ValueError("Missing render pass clock snapshots")
        pairs, rejected = set(), set()
        for index, frame in enumerate(frames, first):
            # Deduplicate repeated readbacks only within this clock epoch.
            if include_draws:
                pairs.update(self.draws[index])
            for away, back, error in frame:
                if error > MAX_EDGE_NS:
                    # A switch can even interrupt recording the snapshot itself.
                    rejected.add(index)
                    continue
                if 0 < away < back:
                    pairs.add((away, back))
        return pairs, rejected

    def overlap(self, first, stop):
        pairs, rejected = self.intervals(first, stop)
        return switch_overlap(pairs), rejected

def align(folder, entries, sweep=None, guard_ns=30_000, *, read_range=None):
    if guard_ns < 0:
        raise ValueError("Negative guard")
    samples = read_samples(folder / "qp.csv")
    # Keep the original sample indices even when analyzing separate clock epochs.
    lo, hi = read_range if read_range is not None else (0, len(samples) - 1)
    if not 0 <= lo < hi < len(samples):
        raise ValueError("Invalid QProfiler read range")
    samples = samples[lo:hi + 1]
    log = (folder / "log.txt").read_text(encoding="utf8")
    offset, windows, uncertainty = clock_window(log, samples)
    pad = guard_ns + uncertainty
    commands, hashes = [], []
    snapshots = Snapshots()
    scenes, _, _ = extract(folder / "trace.txt", hashes, command_windows=commands, on_event=snapshots.observe)
    first, stop, matched, worst = identify(commands, windows)
    if len(snapshots.frames) != len(commands) or None in scenes[first:stop]:
        raise ValueError("Expected one four-draw SYSMEM pass per command")
    overlap, rejected = snapshots.overlap(first, stop)
    unanchored = [i + 1 for i in range(first, stop) if i not in matched]
    matched -= rejected
    programs = defaultdict(set)
    for exe in entries.values():
        programs[exe["digest"]].add(exe["entry"])
    for pair in hashes[first:stop]:
        if not pair or programs[pair[0]] != {"vertexMdiMain"} or programs[pair[1]] != {"fragmentOpaqueMain"}:
            raise ValueError("Missing or ambiguous leading Opaque MDI binary")
    path = folder / "frame.log"
    slots = sweep_slots(path, SWEEPS[sweep]) if sweep else {}
    selection = set(re.findall(r"OpaqueProbe mode=(\d+)", log))
    if (sweep and selection != {str(sweep)}) or (not sweep and selection - {"0"}):
        raise ValueError("Probe mode not confirmed")
    times = {}
    for key, value in re.findall(r"frame_id=(\d+) gpu_span_ms=([\d.]+)", path.read_text(encoding="utf8")):
        frame = int(key)
        if first < frame <= stop:
            if frame in times:
                raise ValueError("Duplicate frame timer")
            times[frame] = float(value)

    frames = []
    for i in range(first, stop):
        frame = i + 1
        begin, end = commands[i]
        left, right = scenes[i][:2]
        if not begin <= left < right <= end or frame not in times or (sweep and frame not in slots):
            raise ValueError(f"Invalid scene or missing timer at {frame}")
        raw = (right - left) / 1e6
        if not raw <= times[frame] + .0001 <= (end - begin) / 1e6 + .0002:
            raise ValueError(f"Timer outside command at {frame}")
        switched = overlap(left, right) / 1e6
        frames.append(dict(frame=frame, mode=SWEEPS[sweep][slots[frame]] if sweep else 0,
                           gpu_ms=times[frame], command_switch_ms=overlap(begin, end) / 1e6,
                           opaque_ms=raw, opaque_switch_ms=switched, opaque_net_ms=raw - switched,
                           vs=hashes[i][0], fs=hashes[i][1]))
    if sweep:
        geometry_stats(path, first, [r["opaque_ms"] for r in frames],
                       [r["opaque_net_ms"] for r in frames], SWEEPS[sweep], hashes)

    # Consecutive API calls bracket a read interval. Use the *outer* bounds
    # plus a margin. Never split a counter value among draws or remove only
    # the switched fraction of a sample.
    starts = [command[0] for command in commands[first:stop]]
    if any(b <= a for a, b in zip(starts, starts[1:])):
        raise ValueError("Non-monotonic commands inside the selected epoch")
    reads, counts = [], Counter()
    by_frame = defaultdict(list)
    for index, (prev, cur) in enumerate(zip(samples, samples[1:]), lo + 1):
        a = prev[0] - offset - pad
        b = cur[1] - offset + pad
        local = bisect_right(starts, a) - 1
        i = first + local
        if i not in matched or b > commands[i][1]:
            counts["outside_or_boundary"] += 1
            continue
        if overlap(a, b):
            counts["switched"] += 1
            continue
        left, right = scenes[i][:2]
        opaque = left <= a and b <= right
        counts["opaque" if opaque else "command_only"] += 1
        # Describe the two outer API timestamps in units of draw duration.
        # The guard bounds acceptance only. The hardware latch time is unknown.
        row = dict(sample=index, frame=i + 1, mode=frames[local]["mode"], opaque=int(opaque),
                   earliest_ns=prev[0], latest_ns=cur[1],
                   opaque_center=((a - left) + (b - left)) / (2 * (right - left)) if opaque else None,
                   opaque_span=(b - a - 2 * pad) / (right - left) if opaque else None, **cur[2])
        reads.append(row)
        by_frame[i + 1].append(row)
    frames = [r for r in frames if r["frame"] - 1 in matched]
    for frame in frames:
        valid = by_frame[frame["frame"]]
        local = [r for r in valid if r["opaque"]]
        frame.update(samples=len(valid), opaque_samples=len(local),
                     command_mhz=statistics.median(r[FREQ] for r in valid) if valid else None,
                     opaque_mhz=statistics.median(r[FREQ] for r in local) if local else None)
    if not counts["opaque"]:
        raise ValueError("No complete Opaque intervals. Reduce the poll interval or use a heavier view.")
    report = dict(first=first + 1, last=stop, first_read=lo, last_read=hi, unanchored_frames=len(unanchored),
                  unanchored_frame_ids=unanchored,
                  snapshot_rejected_frames=sorted(i + 1 for i in rejected),
                  offset_ns=offset, max_clock_error_ns=uncertainty,
                  max_edge_error_ns=worst, guard_ns=guard_ns, samples=len(samples) - 1,
                  interval_counts=dict(counts),
                  poll_us=gpu_layers.distribution((b[0] - a[0]) / 1000 for a, b in zip(samples, samples[1:])),
                  read_us=gpu_layers.distribution((b - a) / 1000 for a, b, _ in samples))
    return frames, reads, report


def summarize(frames, reads, target=None, tolerance=3):
    """Equal frame weights. Restrict to unswitched Opaque draws with fully interior samples."""
    if not math.isfinite(tolerance) or tolerance < 0 or (target is not None and
                                                         (not math.isfinite(target) or target <= 0)):
        raise ValueError("Invalid frequency range")
    groups = defaultdict(list)
    for row in reads:
        if row["opaque"]:
            groups[row["frame"]].append(row)
    results = {}
    for mode in sorted({f["mode"] for f in frames}):
        same = [f for f in frames if f["mode"] == mode]
        fields = defaultdict(list)
        changes = defaultdict(list)
        for f in same:
            local = groups[f["frame"]]
            if not local or f["opaque_switch_ms"] > 0:
                continue
            freq = [r[FREQ] for r in local]
            if target is not None and (max(freq) - min(freq) > tolerance or
                                       abs(statistics.median(freq) - target) > tolerance):
                continue
            fields["opaque_ms"].append(f["opaque_ms"])
            for key in local[0]:
                if key not in SAMPLE_METADATA:
                    fields[key].append(statistics.median(row[key] for row in local))
            # One contrast per draw. Enforce a stable observed clock even
            # when the user did not request a particular frequency band.
            if len(local) >= 2 and min(freq) > 0 and max(freq) - min(freq) <= tolerance:
                early, late = local[0], local[-1]
                for key in early:
                    if key not in SAMPLE_METADATA or key in ("opaque_center", "opaque_span"):
                        changes[key].append(late[key] - early[key])
        results[mode] = dict(total=len(same), matched=len(fields.get("opaque_ms", [])),
                             last_minus_first={k: gpu_layers.distribution(v) for k, v in changes.items()},
                             measurements={k: gpu_layers.distribution(v) for k, v in fields.items()})
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--isa", type=Path, required=True, help="Matching raw/index.tsv")
    parser.add_argument("--sweep", type=int, choices=(34, 35))
    parser.add_argument("--mhz", type=float, help="Limit the per-mode summary to this measured frequency band")
    parser.add_argument("--tolerance", type=float, default=3, help="Max median difference and in-draw spread in MHz")
    parser.add_argument("--guard-ns", type=int, default=30000)
    args = parser.parse_args()
    isa = gpu_layers.compile_stats(args.isa)
    if isa["errors"]:
        parser.error("Incomplete shader export")
    frames, reads, report = align(args.folder, isa["executables"], args.sweep, args.guard_ns)
    report.update(mhz=args.mhz, tolerance_mhz=args.tolerance,
                  modes=summarize(frames, reads, args.mhz, args.tolerance))
    for key, rows in (("frames", frames), ("samples", reads)):
        with (args.folder / f"qp_{key}.csv").open("w", encoding="utf8", newline="") as stream:
            writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
            writer.writeheader()
            writer.writerows(rows)
    (args.folder / "qp_info.json").write_text(json.dumps(report, indent=2), encoding="utf8")
    print("Intervals", report["interval_counts"])
    print("Matched Opaque frames", {k: v["matched"] for k, v in report["modes"].items()})


if __name__ == "__main__":
    main()
