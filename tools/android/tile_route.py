"""Correlate the M60 software grass and SYSMEM draw timeline with slow GPU frames."""
import argparse
import csv
import json
import re
from collections import defaultdict
from pathlib import Path

import gpu_layers
from capture_gpu_layers import Device
from opaque_probe import (command_breakdown, extract, frame_switches,
                          slowest_frames, switch_overlap)


COMPUTE = ("grassClear", "grassBlades")
FRAGMENT = ("fragmentOpaqueMain", "fragmentMdiMain", "grassSurface", "fragmentHdrMain")
STAGE_NAMES = dict(zip(FRAGMENT, ("opaque", "alpha", "grassSurface", "lighting")))
GRASS_FIRST = ("grassSurface", "fragmentOpaqueMain", "fragmentMdiMain", "fragmentHdrMain")
PREFIX = ("grassClear", "to_blades", "grassBlades", "to_pass", "setup")
SUFFIX = ("to_lighting", "lighting", "tail")
LATE = PREFIX + ("opaque", "to_alpha", "alpha", "to_grass", "grassSurface") + SUFFIX
EARLY = PREFIX + ("grassSurface", "to_opaque", "opaque", "to_alpha", "alpha") + SUFFIX
SEGMENTS = LATE + ("to_opaque",)


class RouteCapture(Device):
    def settings(self, properties):
        return super().settings({**properties, "mesa.gpu.traces": "print,indirects", "mgip.stats": "0"})


class TileMarkers:
    """Match the two compute dispatches and four draw programs by executable digest."""

    def __init__(self, executables):
        self.entries = {}
        for exe in executables.values():
            digest = exe.get("digest")
            if digest and self.entries.setdefault(digest, exe["entry"]) != exe["entry"]:
                # An ambiguous digest cannot identify a pass by itself.
                self.entries[digest] = None
        self.frames = []
        self.clock_errors = []
        self.reset()

    def reset(self):
        self.start = None
        self.compute = []
        self.fragments = []
        self.current = None
        self.in_command = False

    @staticmethod
    def digest(args, stage):
        match = re.search(rf"\b{stage}_sha1=([0-9a-f]+),", args)
        return match[1] if match else None

    def program(self, args, stage):
        return self.entries.get(self.digest(args, stage))

    def observe(self, stamp, event, args):
        if event == "start_cmd_buffer":
            self.reset()
            self.in_command = True
        elif event == "end_cmd_buffer":
            self.reset()
        elif event == "start_compute":
            self.current = (self.digest(args, "cs"), stamp)
        elif event == "end_compute":
            if self.current and self.entries.get(self.current[0]) in COMPUTE:
                self.compute.append((*self.current, stamp))
            self.current = None
        elif event == "start_render_pass" and "attachment_count=6," in args:
            self.start = stamp
            self.fragments = []
        elif event == "start_draw" and self.start is not None:
            self.fragments.append(self.digest(args, "fs"))
        elif event == "end_render_pass" and self.start is not None:
            clock = re.search(r"p0Away=\d+, p0Back=\d+, p0Now=(\d+)", args)
            # The snapshot must belong to this pass. Other passes can also
            # report the same switch and must not mask an uninstrumented frame.
            ticks = int(clock[1]) if clock else 0
            self.clock_errors.append(abs(ticks * 1_000_000_000 // 19_200_000 - stamp) if ticks else None)
            order = tuple(self.entries.get(d) for d in self.fragments)
            valid = (self.in_command and order in (FRAGMENT, GRASS_FIRST)
                     and tuple(self.entries[item[0]] for item in self.compute) == COMPUTE)
            if valid:
                prefix = (*self.compute[0][1:], *self.compute[1][1:], self.start)
                shaders = {self.entries[d]: d for d, _, _ in self.compute}
                shaders.update({STAGE_NAMES[name]: d for name, d in zip(order, self.fragments)})
                self.frames.append((prefix, order == GRASS_FIRST, shaders))
            else:
                self.frames.append(None)
            self.start = None


def segments(bounds, overlap, grass_first=False):
    labels = EARLY if grass_first else LATE
    if len(bounds) != len(labels) + 1 or sorted(bounds) != list(bounds):
        raise ValueError("Unordered tile timestamps")
    # Keep an identical CSV schema for both orders. The unused gap is zero.
    row = {name + suffix: 0.0 for name in SEGMENTS for suffix in ("_ms", "_switch_ms")}
    row["grass_first"] = int(grass_first)
    for name, start, end in zip(labels, bounds[:-1], bounds[1:], strict=True):
        off = overlap(start, end)
        row[name + "_ms"] = (end - start - off) / 1e6
        row[name + "_switch_ms"] = off / 1e6
    return row


class CommandGaps:
    """Intervals between top-level trace events, not a hardware idle-time metric."""

    def __init__(self, markers):
        self.markers = markers
        self.frames = []
        self.spans = None
        self.open_event = None

    def observe(self, stamp, event, args):
        scene = event == "start_render_pass" and "attachment_count=6," in args
        if scene:
            # Retain the ordinal even for an incomplete warmup command.
            self.frames.append(self.spans)
        if event == "start_cmd_buffer":
            self.spans = []
            self.open_event = None
        elif self.spans is None:
            return
        elif event == "end_cmd_buffer":
            if self.open_event:
                self.spans.append(None)
            self.spans = None
        elif scene:
            if self.open_event:
                self.spans.append(None)
            self.open_event = ("render_pass", "TileDeferred", stamp)
        elif self.open_event and event == "end_" + self.open_event[0]:
            _, label, start = self.open_event
            self.spans.append((label, start, stamp))
            self.open_event = None
        elif self.open_event and self.open_event[0] == "render_pass":
            # Nested IB events can be printed out of timestamp order.
            if event == "start_draw" and self.open_event[1] == "render_pass":
                fragment = self.markers.program(args, "fs")
                if fragment:
                    self.open_event = ("render_pass", "render_pass/" + fragment, self.open_event[2])
        elif event.startswith("start_"):
            if self.open_event:
                self.spans.append(None)
            kind = event[6:]
            label = self.markers.program(args, "cs") if kind == "compute" else None
            self.open_event = (kind, label or kind, stamp)
        elif event.startswith("end_"):
            self.spans.append(None)

    def summarize(self, rows, commands, window, overlap):
        return self.summarize_spans(rows, commands, self.frames[window], overlap)

    @staticmethod
    def summarize_spans(rows, commands, frame_spans, overlap):
        """Accumulate all occurrences of each transition per selected frame."""
        totals = {}
        slow_count = sum(r["slow"] for r in rows)
        for row, spans, (first, last) in zip(rows, frame_spans, commands, strict=True):
            if not spans or None in spans:
                raise ValueError(f"Incomplete command events at frame {row['frame']}")
            previous, end = None, first
            net = switched = 0
            for name, begin, stop in spans:
                if not end <= begin <= stop <= last:
                    raise ValueError(f"Unordered command events at frame {row['frame']}")
                if previous:
                    off = overlap(end, begin)
                    gap = begin - end - off
                    net += gap
                    switched += off
                    key = previous + " -> " + name
                    entry = totals.setdefault(key, [0, 0, 0, 0])
                    entry[0] += 1
                    entry[1] += gap
                    entry[2] += off
                    if row["slow"]:
                        entry[3] += gap
                previous, end = name, stop
            row.update(cmd_gap_ms=net / 1e6, cmd_gap_switch_ms=switched / 1e6,
                       cmd_gap_count=len(spans) - 1)
        return {label: dict(count=n, net_ms_per_frame=net / (1e6 * len(rows)),
                            switch_ms_per_frame=off / (1e6 * len(rows)),
                            slow_net_ms_per_frame=slow / (1e6 * slow_count))
                for label, (n, net, off, slow) in sorted(totals.items())}


# M60 runs four visibility patches, then either blits or writes the panel directly.
# Require an exact tail so a new dispatch cannot silently shift attribution.
POST_EVENTS = {
    "AOPass": ("kernelGTAO", "kernelAODenoise"),
    "ForwardPass": ("transparentVisibilityPatchMain",) * 4 + ("render_pass/fragmentMdiMain",),
    "TAAResolvePass": ("render_pass/fragmentTAAResolveMain",),
    "BloomPrefilter": ("render_pass/fragmentBloomPrefilterMain",),
    "BloomDownsample": (("render_pass/fragmentBloomDownsampleMain",) * 2
                        + ("render_pass/fragmentBloomUpsampleMain",) * 2),
    "FinalColor": ("render_pass/fragmentFinalColorMain",),
    "Present": ("clear_color_image", "blit_image"),
}


DIRECT_POST_EVENTS = {k: v for k, v in POST_EVENTS.items() if k != "Present"}


def post_options(parser):
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--post", action="store_true", help="Check M60 post processing including the letterbox blit")
    mode.add_argument("--direct-post", action="store_true", help="Check M60 post processing ending at FinalColor")


def post_timings(rows, frames, log, overlap, *, direct=False):
    """Annotate validated commands. The subtraction only covers observed switches."""
    timers = {row["frame"]: {} for row in rows}
    for fid, name, duration in re.findall(r"pass_gpu\s+(\d+)\s+(\w+)\s+([\d.]+)", log):
        frame = int(fid)
        if frame not in timers or name not in POST_EVENTS:
            continue
        if name in timers[frame]:
            raise ValueError(f"Duplicate {name} timer at frame {frame}")
        timers[frame][name] = float(duration)
    events = DIRECT_POST_EVENTS if direct else POST_EVENTS
    expected = [event for group in events.values() for event in group]
    for row, spans in zip(rows, frames, strict=True):
        frame = row["frame"]
        labels = [event for event, _, _ in spans]
        if labels.count("TileDeferred") != 1 or labels[-len(expected)-1:] != ["TileDeferred", *expected]:
            raise ValueError(f"Unexpected post sequence at frame {frame}")
        if timers[frame].keys() != events.keys():
            raise ValueError(f"Incomplete post timers at frame {frame}")
        index = len(spans) - len(expected)
        for name, group in events.items():
            start = spans[index][1]
            if name == "AOPass":
                first_end, second_begin, second_end = spans[index][2], spans[index + 1][1], spans[index + 1][2]
                if not start < first_end <= second_begin < second_end:
                    raise ValueError(f"Invalid AO dispatch order at frame {frame}")
                # The gap includes all observed work between the two markers.
                # It is not a measurement of pure memory-barrier latency.
                for label, a, b in ((group[0], start, first_end), ("ao_gap", first_end, second_begin),
                                    (group[1], second_begin, second_end)):
                    away = overlap(a, b) if b > a else 0
                    if not 0 <= away <= b - a:
                        raise ValueError(f"Invalid AO switch overlap at frame {frame}")
                    row[label + "_switch_ms"] = away / 1e6
                    row[label + "_net_ms"] = (b - a - away) / 1e6
            index += len(group)
            stop = spans[index - 1][2]
            raw = timers[frame][name]
            boundary = raw - (stop - start) / 1e6
            if boundary < -.0001 or raw > row["gpu_ms"] + .0001:
                raise ValueError(f"Inconsistent {name} timer at frame {frame}")
            off = overlap(start, stop) / 1e6
            row[name + "_ms"] = raw
            row[name + "_switch_ms"] = off
            row[name + "_net_ms"] = raw - off
            row[name + "_boundary_ms"] = boundary
        if direct:
            row["direct_present"] = 1
            continue
        for name, start, stop in spans[-2:]:
            row[name + "_net_ms"] = (stop - start - overlap(start, stop)) / 1e6


def program_stats(rows, executables):
    """Count each draw once, including when several pipelines share its binary."""
    ids = defaultdict(list)
    for key, exe in executables.items():
        if exe.get("digest"):
            ids[exe["digest"]].append(key)
    result = {}
    for stage in (*COMPUTE, *STAGE_NAMES.values()):
        groups = defaultdict(list)
        for row in rows:
            groups[row[stage + "_digest"]].append(row)
        result[stage] = {}
        for digest, samples in groups.items():
            fields = (stage + "_ms", stage + "_switch_ms", "gpu_ms", "tile_ms")
            result[stage][digest] = {
                "executables": ids[digest],
                "slow_frames": sum(r["slow"] for r in samples),
                **{k: gpu_layers.distribution(r[k] for r in samples) for k in fields},
            }
    return result


def analyze(trace, log, executables, warmup, frames, *, gaps=False, programs=False, post=False, direct_post=False):
    if frames <= 0 or warmup < 0:
        raise ValueError("Invalid frame range")
    markers = TileMarkers(executables)
    timeline = CommandGaps(markers) if gaps or post or direct_post else None

    def observe(stamp, event, args):
        markers.observe(stamp, event, args)
        if timeline:
            timeline.observe(stamp, event, args)

    draws, commands = [], []
    passes, pairs, _ = extract(trace, draw_windows=draws, command_windows=commands,
                               on_event=observe)
    window = slice(warmup, warmup + frames)
    errors = markers.clock_errors[window]
    if len(errors) != frames or any(e is None or e > 100_000 for e in errors):
        raise ValueError("Missing or inconsistent GPU clock markers")
    clock = gpu_layers.distribution(errors)
    overlap = switch_overlap(pairs)
    selected = (passes[window], markers.frames[window], draws[window], commands[window])
    if any(len(seq) != frames or None in seq for seq in selected):
        raise ValueError("Expected two grass dispatches and four matching SYSMEM draws per frame")

    rows, intervals, extended = [], [], []
    for scene, (prefix, grass_first, shaders), group, command in zip(*selected, strict=True):
        _, _, last_draw, ib, end = scene
        if not command[0] <= prefix[0] or not last_draw <= ib <= end <= command[1]:
            raise ValueError("Invalid SYSMEM command bounds")
        bounds = (*prefix, *(stamp for draw in group for stamp in draw), end)
        rows.append(segments(bounds, overlap, grass_first))
        if programs:
            rows[-1].update({stage + "_digest": digest for stage, digest in shaders.items()})
        # Expand the timed window back to the start of the grass clear.
        start = prefix[0]
        opaque_start, opaque_end = group[1 if grass_first else 0]
        intervals.append(((end - start) / 1e6, overlap(opaque_start, opaque_end) / 1e6,
                          (overlap(start, opaque_start) + overlap(opaque_end, last_draw)) / 1e6,
                          overlap(last_draw, end) / 1e6))
        extended.append((start, *scene[1:]))

    timers = frame_switches(log, warmup, intervals)["rows"]
    observed = command_breakdown(commands[window], extended, timers, overlap)["rows"]
    for row, timer, off in zip(rows, timers, observed, strict=True):
        row.update(frame=timer["frame"], gpu_ms=timer["gpu_ms"], tile_ms=timer["tile_ms"],
                   tile_boundary_ms=timer["tile_ms"] - timer["window_ms"],
                   tile_switch_ms=timer["switch_ms"], switch_min_ms=off["lower_ms"],
                   switch_max_ms=off["upper_ms"])
        row["outside_ms"] = row["gpu_ms"] - row["tile_ms"] - off["before_ms"] - off["after_ms"]
        # Include all known switch intervals just once, even if a switch spans several draws.
        total = (sum(row[k + "_ms"] for k in SEGMENTS) + row["switch_min_ms"]
                 + row["tile_boundary_ms"] + row["outside_ms"])
        if abs(total - row["gpu_ms"]) > 1e-6:
            raise ValueError(f"Inconsistent timeline at frame {row['frame']}")
    slow = slowest_frames(rows)
    ids = {row["frame"] for row in slow}
    for row in rows:
        row["slow"] = int(row["frame"] in ids)

    def stats(group):
        return {k: gpu_layers.distribution(row[k] for row in group) for k in rows[0] if k.endswith("_ms")}

    report = dict(clock_error_ns=clock, observed_pairs=len(pairs),
                  grass_first_frames=sum(row["grass_first"] for row in rows))
    if timeline:
        report["command_gaps"] = timeline.summarize(rows, commands[window], window, overlap)
        if post or direct_post:
            post_timings(rows, timeline.frames[window], log.read_text(encoding="utf8"), overlap, direct=direct_post)
    if programs:
        report["programs"] = program_stats(rows, executables)
    report.update(all_frames=stats(rows), slowest_5pct=stats(slow))
    return rows, report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="Switch trace folder with frame.log and trace.txt")
    parser.add_argument("--isa", type=Path, required=True, help="Matching raw/index.tsv from an ISA run")
    parser.add_argument("--serial", help="Capture a fresh route into a new folder on this device")
    parser.add_argument("--frames", default=7200, type=int)
    parser.add_argument("--gaps", action="store_true", help="Include gaps between top-level trace events")
    parser.add_argument("--programs", action="store_true", help="Group work by executed CS and FS digest")
    post_options(parser)
    args = parser.parse_args()
    if not 1 <= args.frames <= 7200:
        parser.error("Expected 1 to 7200 frames")
    isa = gpu_layers.compile_stats(args.isa)
    if isa["errors"]:
        parser.error("Incomplete shader export")
    folder = args.folder
    if args.serial:
        if folder.exists():
            parser.error("Capture requires a new destination")
        RouteCapture(args.serial).run(folder, "detail", -1, args.frames + 120, 10)
    rows, report = analyze(folder / "trace.txt", folder / "frame.log", isa["executables"],
                           120, args.frames, gaps=args.gaps, programs=args.programs, post=args.post,
                           direct_post=args.direct_post)
    with (folder / "tile_frames.csv").open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    (folder / "tile_route.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print("Diagnostic GPU ms", report["all_frames"]["gpu_ms"], "slow frames", sum(r["slow"] for r in rows))


if __name__ == "__main__":
    main()
