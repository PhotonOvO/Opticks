"""Short, off-by-default Opaque MDI experiments for Opticks GPU Test on Turnip.

Use an MGIP_OPAQUE_PROBE build only. Most nonzero modes deliberately change the image.
Mode 36 needs tilehizlod and preserves triangles while varying MDI command boundaries.
Only timing runs count towards frame P95. A switch trace additionally requires
the timestamp-instrumented Turnip driver, not a stock or counter-only capture.
"""
import argparse
from bisect import bisect_right
import json
import re
import statistics
import uuid
from pathlib import Path

import gpu_layers
from capture_gpu_layers import Device, PACKAGE

MODES = (
    "reference", "no base texture", "no normal map", "no metal/rough texture",
    "no extra AO or emissive", "no roughness AA", "no texture path",
    "constant MRT", "constant MRT, writes masked", "normal fetch without TBN",
    "zero motion", "depth read only", "depth disabled", "cull both faces, depth disabled",
    "discard after VS", "discard, constant position", "discard, fetch position",
    "discard, rigid transform", "depth only, rigid transform", "alternating geometry",
    "full shaders, cull both faces", "full shaders, depth never without writes",
    "full shaders, read-only depth", "full shaders, depth disabled",
    "full shaders, depth always with writes", "alternating full-depth controls",
    "zero instances", "zero indices", "first triangle", "up to eight triangles",
    "quarter prefixes", "half prefixes", "three-quarter prefixes", "alternating front end",
    "alternating geometry, depth and material",
    "uniform material controls with one linked shader pair",
    "alternating opaque draw splits",
)
SPLIT_SWEEP = 36
SPLIT_NAMES = ("original", "empty", "halves", "first_triangle")

GEOMETRY_MODES = (8, 11, 12, 13, 14, 15, 16, 17, 18)
SWEEPS = {19: GEOMETRY_MODES, 25: (15, 14, 8, 20, 21, 0, 22, 23, 24),
          33: (26, 27, 28, 29, 30, 31, 32, 15, 14),
          34: (15, 14, 8, 20, 21, 7, 6, 0, 22),
          35: (0, 1, 2, 3, 4, 5, 6, 7, 9)}
MATERIAL_DELTAS = ((14, 15), (8, 14), (20, 14), (21, 20), (7, 8),
                   (6, 7), (0, 6), (0, 7), (22, 0))
FRONT_DELTAS = ((27, 26), (28, 27), (29, 28), (30, 29), (31, 30),
                (32, 31), (15, 32), (15, 28), (14, 15))
DEPTH_DELTAS = ((14, 15), (8, 14), (20, 14), (21, 20), (0, 21),
                (22, 23), (24, 23), (22, 0))


class Probe(Device):
    """Use the normal capture lifecycle, including property and refresh restoration."""

    def settings(self, properties):
        properties["mgip.p0"] = str(self.mode)
        if self.freeze_jitter:
            properties["mgip.jitter"] = "0"
        if self.kind == "switch":
            properties["mesa.gpu.traces"] = "print,indirects"
            properties["mgip.stats"] = "0"
        elif self.kind == "workload":
            properties["mgip.stats"] = "1"
        elif self.kind == "diagnostic":
            properties.update({"mesa.gpu.traces": "print", "mesa.gpu.tracefile": self.trace,
                               "mesa.tu.gpu.tracepoint": "+draw", "mgip.stats": "10"})
        return super().settings(properties)

    def capture(self, dest, mode, kind, pose, frames, *, freeze_jitter=False):
        self.freeze_jitter = freeze_jitter
        self.mode, self.kind = mode, kind
        self.trace = f"/data/user/0/{PACKAGE}/files/tu-p0-{uuid.uuid4().hex}.txt"
        run_kind = {"switch": "detail", "diagnostic": "isa", "timing": "timing", "workload": "timing"}[kind]
        if kind == "workload" and mode in (34, 35):
            # Export the linked binaries for matching the separate QProfiler trace.
            run_kind = "isa"
        self.run(dest, run_kind, pose, frames + 120, 10)
        if kind == "diagnostic":
            self.pull_private(["cat", self.trace], dest / "trace.txt")
            self.shell(f"run-as {PACKAGE} rm -f {self.trace}")
        log = (dest / "log.txt").read_text(encoding="utf8")
        if set(re.findall(r"OpaqueProbe mode=(\d+)", log)) != {str(mode)}:
            raise RuntimeError("Probe mode was not confirmed by the running build")
        l2, l4 = gpu_layers.frame_stats(dest / "frame.log", 120, frames)
        report = dict(mode=mode, label=MODES[mode], kind=kind, pose=pose,
                      freeze_jitter=freeze_jitter, L2=l2, L4=l4)
        if mode == SPLIT_SWEEP:
            if kind == "workload" and (not l2["enabled"] or l2["period"] != 1 or l2["read_errors"]):
                raise RuntimeError("Expected valid statistics on every frame")
            report["split"] = split_stats(dest / "frame.log", 120, frames, kind == "workload")
            report["route_start"] = self.route_start
        elif kind == "diagnostic":
            isa = gpu_layers.compile_stats(dest / "raw/index.tsv")
            trace = gpu_layers.trace_stats(dest / "trace.txt", isa["executables"], 120, frames)
            if isa["errors"] or trace["missing"] or l2["read_errors"] or not l2["scopes"]:
                raise RuntimeError("Incomplete probe diagnostics")
            report.update(L1=isa, tu=trace)
        elif kind == "workload":
            if not l2["enabled"] or l2["period"] != 1 or l2["read_errors"]:
                raise RuntimeError("Expected valid statistics on every frame")
            report["opaque_workload"] = sweep_workload(dest / "frame.log", 120, frames, SWEEPS[mode])
            if run_kind == "isa":
                report["L1"] = gpu_layers.compile_stats(dest / "raw/index.tsv")
                if report["L1"]["errors"]:
                    raise RuntimeError("Incomplete linked program export")
        elif kind == "switch":
            report["switch"] = analyze_switches(dest / "trace.txt", 120, frames,
                                                 dest / "frame.log" if mode in SWEEPS else None,
                                                 SWEEPS.get(mode, GEOMETRY_MODES),
                                                 frame_log=dest / "frame.log")
        (dest / "data.json").write_text(json.dumps(report, indent=2), encoding="utf8")
        print(kind, pose, mode, MODES[mode], l4["gpu_ms"], flush=True)


def draw_switch(stamp, args):
    """A draw snapshot supplements, but never replaces, the render pass clock."""
    marker = re.search(r"p0Away=(\d+), p0Back=(\d+)\b", args)
    if marker:
        away, back = (int(t) * 1_000_000_000 // 19_200_000 for t in marker.groups())
        if 0 < away < back <= stamp:
            return away, back
    return None


def extract(path, opaque_shaders=None, draw_windows=None, command_windows=None, *, on_event=None):
    """Pair by event type. SYSMEM prints the end of the IB before its nested draws."""
    passes, pairs, clocks = [], set(), []
    scene, opaque, ib = None, None, None
    command = None
    event = re.compile(r"^(\d+)\s+[+-]\d+: (\w+)\s*(.*)$")
    with path.open(encoding="utf8", errors="replace") as source:
        for line in source:
            match = event.match(line)
            if not match:
                continue
            stamp, name, args = match.groups()
            stamp = int(stamp)
            if on_event is not None:
                on_event(stamp, name, args)
            if name == "end_draw" and "p0Away=" in args:
                if pair := draw_switch(stamp, args):
                    pairs.add(pair)
            if name == "start_cmd_buffer" and command_windows is not None:
                command = stamp, len(passes)
            elif name == "end_cmd_buffer" and command is not None:
                start, ordinal = command
                # Only a single scene pass can identify a frame unambiguously.
                if len(passes) == ordinal + 1:
                    command_windows[ordinal] = (start, stamp)
                command = None
            elif name == "start_render_pass":
                scene = [] if "attachment_count=6," in args else None
                starts = []
                opaque = ib = None
                shaders = None
            elif name == "end_render_pass":
                markers = re.search(r"p0Away=(\d+), p0Back=(\d+), p0Now=(\d+)", args)
                if markers:
                    # The same 19.2 MHz clock as Turnip's u_trace timestamps.
                    away, back, now = (int(t) * 1_000_000_000 // 19_200_000 for t in markers.groups())
                    if now:
                        clocks.append(abs(now - stamp))
                    if 0 < away < back <= now:
                        pairs.add((away, back))
                if scene is not None:
                    if command_windows is not None:
                        command_windows.append(None)
                    if draw_windows is not None:
                        # Keep the same ordinal as passes, including empty startup passes.
                        draw_windows.append(tuple(zip(starts, scene)) if len(starts) == len(scene) == 4 else None)
                    if opaque_shaders is not None:
                        opaque_shaders.append(shaders)
                    if len(scene) != 4 or ib is None or opaque is None or "tiledRender=false" not in args:
                        # Some initial frames have no geometry. Retain their ordinal.
                        passes.append(None)
                    else:
                        passes.append((opaque, scene[0], scene[-1], ib, stamp))
                scene = None
            elif scene is not None and name == "start_draw":
                starts.append(stamp)
                if len(starts) > 1:
                    continue
                opaque = stamp
                if opaque_shaders is not None:
                    hashes = re.search(r"vs_sha1=([0-9a-f]+), .*?fs_sha1=([0-9a-f]+),", args)
                    shaders = hashes.groups() if hashes else None
            elif scene is not None and name == "end_draw_ib_sysmem":
                ib = stamp
            elif scene is not None and name == "end_draw":
                scene.append(stamp)
    return passes, sorted(pairs), clocks


def split_stats(frame_path, warmup, frames, workload=False):
    """Group requested splits by frame. Large or unsorted streams retain the original commands."""
    if warmup % 8 or frames <= 0 or frames % 8:
        raise ValueError("Draw splits require complete eight-frame blocks")
    text = frame_path.read_text(encoding="utf8")
    fields = {}

    def put(frame, name, value):
        if warmup < frame <= warmup + frames:
            row = fields.setdefault(frame, {})
            if name in row:
                raise ValueError(f"Duplicate {name} at frame {frame}")
            row[name] = value

    for frame, mode in re.findall(r"^split_mode (\d+) (\d+)$", text, re.M):
        put(int(frame), "mode", int(mode))
    for frame, ms in re.findall(r"frame_id=(\d+) gpu_span_ms=([\d.]+)", text):
        put(int(frame), "gpu_ms", float(ms))
    for frame, ms in re.findall(r"^pass_gpu\t(\d+)\tTileDeferred\t([\d.]+)$", text, re.M):
        put(int(frame), "tile_ms", float(ms))
    if workload:
        for frame, scope, counts in gpu_layers.workload_rows(text):
            if scope == "OpaqueMDI":
                for name in ("ia_primitives", "vs", "clip_out", "fs"):
                    put(frame, name, counts[name])
    groups = {name: [] for name in SPLIT_NAMES}
    for frame in range(warmup + 1, warmup + frames + 1):
        block, phase = divmod(frame + 7, 8)
        expected = min(phase, 7 - phase) ^ ((block * 2654435769 & 0xffffffff) >> 30)
        row = fields.get(frame, {})
        if row.get("mode") != expected or len(row) != (7 if workload else 3):
            raise ValueError(f"Missing or inconsistent draw split at frame {frame}")
        groups[SPLIT_NAMES[expected]].append(row)
    return {name: {k: gpu_layers.distribution(row[k] for row in rows) for k in rows[0] if k != "mode"}
            for name, rows in groups.items()}


def sweep_slots(frame_path, modes):
    slots = {}
    with frame_path.open(encoding="utf8") as log:
        for line in log:
            if line.startswith("geometry_probe "):
                _, frame, slot = line.split()
                frame, slot = int(frame), int(slot)
                if frame in slots or not 0 <= slot < len(modes):
                    raise ValueError("Duplicate frame or invalid geometry probe")
                slots[frame] = slot
                block, index = divmod(frame, len(modes))
                expected = len(modes) - 1 - index if block % 2 else index
                if slot != expected:
                    raise ValueError(f"Out-of-order geometry tag for frame {frame}")
    return slots


def sweep_workload(frame_path, warmup, frames, modes):
    slots = sweep_slots(frame_path, modes)
    groups = {m: [] for m in modes}
    seen = set()
    for fid, scope, counts in gpu_layers.workload_rows(frame_path.read_text(encoding="utf8")):
        if scope != "OpaqueMDI" or not warmup < fid <= warmup + frames:
            continue
        if fid in seen or fid not in slots:
            raise ValueError(f"Duplicate or untagged OpaqueMDI sample at frame {fid}")
        seen.add(fid)
        mode = modes[slots[fid]]
        if modes == SWEEPS[33]:
            if counts["fs"] or counts["ia_vertices"] != 3 * counts["ia_primitives"]:
                raise ValueError(f"Unexpected rasterization or partial triangle at frame {fid}")
            if mode in (26, 27) and (counts["ia_vertices"] or counts["vs"]):
                raise ValueError(f"Empty draw control still processed geometry at frame {fid}")
        groups[mode].append(counts)
    if len(seen) != frames:
        raise ValueError("Missing OpaqueMDI statistics")
    return {m: {k: gpu_layers.distribution(row[k] for row in rows) for k in gpu_layers.WORKLOAD_FIELDS}
            for m, rows in groups.items()}


def geometry_stats(frame_path, warmup, gross, unmatched, modes=GEOMETRY_MODES, shaders=None):
    """Group the alternating run by recorded pipeline. Intervals are not additive."""
    slots = sweep_slots(frame_path, modes)
    groups = {m: ([], []) for m in modes}
    programs = {}
    for frame, (raw, net) in enumerate(zip(gross, unmatched, strict=True), warmup + 1):
        if frame not in slots:
            raise ValueError(f"Missing geometry tag for frame {frame}")
        mode = modes[slots[frame]]
        if shaders is not None:
            pair = shaders[frame - 1]
            if not pair or programs.setdefault(mode, pair) != pair:
                raise ValueError(f"Missing or inconsistent opaque shader hashes at frame {frame}")
        raw_group, net_group = groups[mode]
        raw_group.append(raw)
        net_group.append(net)
    if any(not raw for raw, _ in groups.values()):
        raise ValueError("Not enough frames for one geometry sweep")
    if modes in (SWEEPS[25], SWEEPS[34]) and shaders is not None:
        if any(programs[m] != programs[0] for m in (20, 21, 22, 23, 24) if m in modes):
            raise ValueError("Full-depth controls do not share the reference VS and FS")
    if modes == SWEEPS[33] and shaders is not None:
        if any(programs[m] != programs[15] for m in range(26, 33)):
            raise ValueError("Front-end controls do not share the minimal VS and FS")
    if modes == SWEEPS[35] and shaders is not None and len(set(programs.values())) != 1:
        raise ValueError("Uniform material controls must share the same VS and FS")
    result = {}
    for mode, (raw, net) in groups.items():
        switched = [a - b for a, b in zip(raw, net, strict=True)]
        result[mode] = dict(label=MODES[mode], gross_ms=gpu_layers.distribution(raw),
                            unmatched_ms=gpu_layers.distribution(net),
                            with_switch=sum(s > 0 for s in switched),
                            observed_switch_ms=gpu_layers.distribution(switched))
        if mode in programs:
            result[mode].update(vs_hash=programs[mode][0], fs_hash=programs[mode][1])
    return result


def paired_deltas(warmup, unmatched, modes, comparisons):
    """Pair forward and reverse sweeps so each mode has the same mean frame index."""
    period = 2 * len(modes)
    samples = {pair: [] for pair in comparisons}
    # Slot zero starts on a multiple of 18. Exclude partial cycles at both edges.
    for start in range(-(warmup + 1) % period, len(unmatched) - period + 1, period):
        cycle = unmatched[start:start + period]
        values = {m: (cycle[i] + cycle[-1 - i]) / 2 for i, m in enumerate(modes)}
        for a, b in samples:
            samples[a, b].append(values[a] - values[b])
    result = {}
    for (a, b), values in samples.items():
        if len(values) < 2:
            raise ValueError("Need two complete mirrored sweeps")
        q1, median, q3 = statistics.quantiles(values, n=4, method="inclusive")
        result[f"{a}-{b}"] = dict(cycles=len(values), p25=q1, p50=median, p75=q3)
    return result


def slowest_frames(rows):
    return sorted(rows, key=lambda row: -row["gpu_ms"])[:(len(rows) + 19) // 20]


def frame_switches(frame_log, warmup, intervals):
    """Pair the measured draw window with the same run's GPU spans by frame ordinal."""
    text = frame_log.read_text(encoding="utf8")
    last = warmup + len(intervals)

    def samples(pattern):
        rows = {}
        for key, value in re.findall(pattern, text):
            fid = int(key)
            if 1 <= fid <= last:
                if fid in rows:
                    raise ValueError(f"Duplicate GPU timing for frame {fid}")
                rows[fid] = float(value)
        if len(rows) != last:
            raise ValueError("Incomplete frame sequence for switch correlation")
        return rows

    gpu = samples(r"frame_id=(\d+) gpu_span_ms=([\d.]+)")
    tile = samples(r"pass_gpu\s+(\d+)\s+TileDeferred\s+([\d.]+)")
    rows = []
    for fid, (window, opaque, remaining, tail) in enumerate(intervals, warmup + 1):
        # Allow only rounding at the frame logger's four-decimal precision.
        if window > tile[fid] + .0001 or tile[fid] > gpu[fid] + .0001:
            raise ValueError(f"Draw window and frame timers disagree at frame {fid}")
        rows.append(dict(frame=fid, gpu_ms=gpu[fid], tile_ms=tile[fid], window_ms=window,
                         opaque_ms=opaque, remaining_draws_ms=remaining, tail_ms=tail,
                         switch_ms=opaque + remaining + tail))
    slow = slowest_frames(rows)

    def summarize(group):
        return dict(frames=len(group), with_switch=sum(row["switch_ms"] > 0 for row in group),
                    switch_ms=gpu_layers.distribution(row["switch_ms"] for row in group),
                    gpu_ms=gpu_layers.distribution(row["gpu_ms"] for row in group))

    return dict(all_frames=summarize(rows), slowest_5pct=summarize(slow), rows=rows)


def draw_breakdown(windows, passes, rows, overlap):
    """Partition the M60 four-draw SYSMEM window. No attribution outside that window."""
    labels = ("OpaqueMDI", "to_alpha", "AlphaMDI", "to_grass", "GrassSurface",
              "to_lighting", "Lighting", "tail")
    slow = {row["frame"] for row in slowest_frames(rows)}
    samples = {label: [] for label in labels}
    for draws, render_pass, row in zip(windows, passes, rows, strict=True):
        bounds = [stamp for draw in draws for stamp in draw] + [render_pass[-1]]
        if bounds != sorted(bounds):
            raise ValueError(f"Unordered draw timestamps at frame {row['frame']}")
        gross = covered = 0
        for label, start, end in zip(labels, bounds[:-1], bounds[1:], strict=True):
            off = overlap(start, end)
            gross += end - start
            covered += off
            samples[label].append((row["frame"] in slow, end - start, off))
        if abs(gross / 1e6 - row["window_ms"]) > 1e-6 or abs(covered / 1e6 - row["switch_ms"]) > 1e-6:
            raise ValueError(f"Draw intervals disagree with frame {row['frame']}")

    def summarize(group):
        return dict(frames=len(group), with_switch=sum(off > 0 for _, _, off in group),
                    gross_ms=gpu_layers.distribution(dt / 1e6 for _, dt, _ in group),
                    observed_switch_ms=gpu_layers.distribution(off / 1e6 for _, _, off in group),
                    unmatched_ms=gpu_layers.distribution((dt - off) / 1e6 for _, dt, off in group))

    return {label: dict(all_frames=summarize(group),
                        slowest_5pct=summarize([r for r in group if r[0]]),
                        remaining=summarize([r for r in group if not r[0]]))
            for label, group in samples.items()}


def command_breakdown(commands, passes, rows, overlap):
    """Bound observed switch time outside the main draw window on single-command M60 frames."""
    slow = {row["frame"] for row in slowest_frames(rows)}
    samples = []
    for (start, end), (first, _, _, _, last), row in zip(commands, passes, rows, strict=True):
        # GPU timestamps bracket a subset of the command. We do not know how the
        # excess is split across its ends. Exclude the entire excess at BOTH
        # ends when extending the already verified draw window. The timer is
        # printed to four decimal places in ms, so allow 50 ns of rounding.
        pad = end - start - round(row["gpu_ms"] * 1e6) + 50
        if not start <= first <= last <= end or pad < 0:
            raise ValueError(f"Command timestamps disagree with frame {row['frame']}")
        before = overlap(min(start + pad, first), first)
        after = overlap(last, max(end - pad, last))
        lower = (before + after) / 1e6 + row["switch_ms"]
        upper = min(row["gpu_ms"] + .00005, overlap(start, end) / 1e6)
        if lower > upper + 1e-6:
            raise ValueError(f"Switch intervals disagree with frame {row['frame']}")
        samples.append(dict(frame=row["frame"], before_ms=before / 1e6, main_ms=row["switch_ms"],
                            after_ms=after / 1e6, lower_ms=lower, upper_ms=upper))

    def summarize(group):
        result = {"frames": len(group)}
        for name in ("before", "main", "after", "lower", "upper"):
            values = [item[name + "_ms"] for item in group]
            result[name] = dict(with_switch=sum(x > 0 for x in values),
                                ms=gpu_layers.distribution(values))
        return result

    return dict(all_frames=summarize(samples), rows=samples,
                slowest_5pct=summarize([s for s in samples if s["frame"] in slow]),
                remaining=summarize([s for s in samples if s["frame"] not in slow]))


def switch_overlap(pairs):
    """Measure the union of observed switch intervals without scanning the route per draw."""
    starts, ends, prefix = [], [], [0]
    for away, back in sorted(pairs):
        if back <= away:
            raise ValueError("Invalid switch interval")
        if ends and away <= ends[-1]:
            prefix[-1] += max(0, back - ends[-1])
            ends[-1] = max(ends[-1], back)
        else:
            starts.append(away)
            ends.append(back)
            prefix.append(prefix[-1] + back - away)

    def covered_until(stamp):
        i = bisect_right(ends, stamp)
        return prefix[i] + (max(0, stamp - starts[i]) if i < len(starts) else 0)

    def overlap(start, end):
        if end < start:
            raise ValueError("Unordered switch window")
        return covered_until(end) - covered_until(start)

    return overlap


def analyze_switches(path, warmup, frames, geometry_log=None, modes=GEOMETRY_MODES, *, frame_log=None):
    # Prefix and full-depth sweeps require matched live programs.
    shaders = [] if modes in (SWEEPS[25], SWEEPS[33], SWEEPS[34], SWEEPS[35]) else None
    windows = [] if frame_log is not None else None
    commands = [] if frame_log is not None else None
    passes, pairs, clocks = extract(path, shaders, windows, commands)
    selected = passes[warmup:warmup + frames]
    if len(selected) != frames or any(p is None for p in selected):
        raise ValueError("Expected one four-draw SYSMEM pass per measured frame")
    if len(clocks) < frames or gpu_layers.distribution(clocks)["p50"] > 100_000:
        raise ValueError("Missing or mismatched clock control. Check indirects and driver version.")

    overlap = switch_overlap(pairs)

    gaps, after_ib, overlaps, residuals = [], [], [], []
    opaque_gross, opaque_net = [], []
    intervals = []
    opaque_hits = hits = long_count = short_hits = 0
    for start, stop, draw, ib, end in selected:
        if not start <= stop <= draw <= ib <= end:
            raise ValueError("Unordered render pass timestamps")
        off = overlap(start, stop)
        opaque_hits += int(off > 0)
        opaque_gross.append((stop - start) / 1e6)
        opaque_net.append((stop - start - off) / 1e6)
        covered = overlap(draw, end)
        if frame_log is not None:
            intervals.append(((end - start) / 1e6, off / 1e6, overlap(stop, draw) / 1e6, covered / 1e6))
        gap = end - draw
        gaps.append(gap / 1e6)
        after_ib.append((end - ib) / 1e6)
        if gap >= 800_000:
            long_count += 1
            hits += int(covered > 0)
            overlaps.append(covered / 1e6)
            residuals.append((gap - covered) / 1e6)
        else:
            short_hits += int(covered > 0)
    result = dict(frames=frames, opaque_with_switch=opaque_hits,
                  opaque_gross_ms=gpu_layers.distribution(opaque_gross),
                  opaque_unmatched_ms=gpu_layers.distribution(opaque_net),
                  opaque_switch_ms=gpu_layers.distribution(
                      a - b for a, b in zip(opaque_gross, opaque_net, strict=True)),
                  clock_error_ns=gpu_layers.distribution(clocks),
                  pairs_in_trace=len(pairs), gap_ms=gpu_layers.distribution(gaps),
                  after_ib_ms=gpu_layers.distribution(after_ib), long_gaps=long_count,
                  long_with_switch=hits, short_with_switch=short_hits,
                  long_overlap_ms=gpu_layers.distribution(overlaps),
                  long_unmatched_ms=gpu_layers.distribution(residuals))
    if frame_log is not None:
        result["frame_switches"] = frame_switches(frame_log, warmup, intervals)
        measured = windows[warmup:warmup + frames]
        # Older traces can have only the initial draw start. Never infer missing boundaries.
        if all(measured):
            result["draw_windows"] = draw_breakdown(
                measured, selected, result["frame_switches"]["rows"], overlap)
        measured_commands = commands[warmup:warmup + frames]
        if all(measured_commands):
            result["command_windows"] = command_breakdown(
                measured_commands, selected, result["frame_switches"]["rows"], overlap)
    if geometry_log is not None:
        result["geometry"] = geometry_stats(geometry_log, warmup, opaque_gross, opaque_net, modes, shaders)
        if modes == SWEEPS[25]:
            result["depth_delta_ms"] = paired_deltas(warmup, opaque_net, modes, DEPTH_DELTAS)
        if modes == SWEEPS[33]:
            result["front_delta_ms"] = paired_deltas(warmup, opaque_net, modes, FRONT_DELTAS)
        if modes == SWEEPS[34]:
            result["material_delta_ms"] = paired_deltas(warmup, opaque_net, modes, MATERIAL_DELTAS)
        if modes == SWEEPS[35]:
            result["uniform_delta_ms"] = paired_deltas(warmup, opaque_net, modes,
                                                       [(0, m) for m in modes if m] + [(6, 7)])
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--out", type=Path, required=True)
    camera = parser.add_mutually_exclusive_group()
    camera.add_argument("--pose", type=int, default=0, choices=range(120), metavar="SECOND")
    camera.add_argument("--route-start", type=int, choices=range(120), metavar="SECOND",
                        help="Move along the route from this second in draw split mode")
    parser.add_argument("--frames", type=int, default=480)
    parser.add_argument("--freeze-jitter", action="store_true",
                        help="Remove projection jitter only for fixed-pose sweep controls")
    parser.add_argument("--kind", choices=("timing", "diagnostic", "switch", "workload"), default="timing")
    parser.add_argument("--modes", nargs="+", type=int, choices=range(len(MODES)), default=[0])
    args = parser.parse_args()
    if not 180 <= args.frames <= 3600:
        parser.error("Use 180 to 3600 measured frames")
    if args.route_start is not None and (args.modes != [SPLIT_SWEEP] or args.freeze_jitter):
        parser.error("A moving camera requires --modes 36 without --freeze-jitter")
    if SPLIT_SWEEP in args.modes and (args.kind not in ("timing", "workload") or args.frames % 8):
        parser.error("Draw splits need timing or workload with a multiple of eight frames")
    if args.freeze_jitter and any(m not in SWEEPS and m != SPLIT_SWEEP for m in args.modes):
        parser.error("Freezing jitter is only supported for sweep controls")
    if args.kind == "workload" and any(m not in SWEEPS and m != SPLIT_SWEEP for m in args.modes):
        parser.error("Per-frame workload requires a sweep")
    if any(m in SWEEPS for m in args.modes) and (args.kind not in ("switch", "workload") or args.frames % 18):
        parser.error("Sweeps need --kind switch or workload and a frame count divisible by 18")
    if args.kind == "switch" and (len(args.modes) != 1 or args.modes[0] not in (0, *SWEEPS)):
        parser.error("Record switches with reference shading or a geometry sweep")
    args.out.mkdir(parents=True)
    device = Probe(args.serial, route_start=args.route_start)
    pose = -1 if args.route_start is not None else args.pose
    for i, mode in enumerate(args.modes):
        device.capture(args.out / f"{i:02d}_{mode}", mode, args.kind, pose, args.frames,
                       freeze_jitter=args.freeze_jitter)


if __name__ == "__main__":
    main()
