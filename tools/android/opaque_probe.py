"""Short, off-by-default Opaque MDI experiments for Opticks GPU Test on Turnip.

Use an MGIP_OPAQUE_PROBE build only. Nonzero modes deliberately change the image.
Only timing runs count towards frame P95. A switch trace additionally requires
the timestamp-instrumented Turnip driver, not a stock or counter-only capture.
"""
import argparse
import json
import re
import uuid
from pathlib import Path

import gpu_layers
from capture_gpu_layers import Device, PACKAGE

MODES = (
    "reference", "no base texture", "no normal map", "no metal/rough texture",
    "no extra AO or emissive", "no roughness AA", "no texture path",
    "constant MRT", "constant MRT, writes masked", "normal fetch without TBN",
    "zero motion",
)


class Probe(Device):
    """Use the normal capture lifecycle, including property and refresh restoration."""

    def settings(self, properties):
        properties["mgip.p0"] = str(self.mode)
        if self.kind == "switch":
            properties["mesa.gpu.traces"] = "print,indirects"
            properties["mgip.stats"] = "0"
        elif self.kind == "diagnostic":
            properties.update({"mesa.gpu.traces": "print", "mesa.gpu.tracefile": self.trace,
                               "mesa.tu.gpu.tracepoint": "+draw", "mgip.stats": "10"})
        return super().settings(properties)

    def capture(self, dest, mode, kind, pose, frames):
        self.mode, self.kind = mode, kind
        self.trace = f"/data/user/0/{PACKAGE}/files/tu-p0-{uuid.uuid4().hex}.txt"
        run_kind = {"switch": "detail", "diagnostic": "isa", "timing": "timing"}[kind]
        self.run(dest, run_kind, pose, frames + 120, 10)
        if kind == "diagnostic":
            self.pull_private(["cat", self.trace], dest / "trace.txt")
            self.shell(f"run-as {PACKAGE} rm -f {self.trace}")
        log = (dest / "log.txt").read_text(encoding="utf8")
        if set(re.findall(r"OpaqueProbe mode=(\d+)", log)) != {str(mode)}:
            raise RuntimeError("Probe mode was not confirmed by the running build")
        l2, l4 = gpu_layers.frame_stats(dest / "frame.log", 120, frames)
        report = dict(mode=mode, label=MODES[mode], kind=kind, pose=pose, L2=l2, L4=l4)
        if kind == "diagnostic":
            isa = gpu_layers.compile_stats(dest / "raw/index.tsv")
            trace = gpu_layers.trace_stats(dest / "trace.txt", isa["executables"], 120, frames)
            if isa["errors"] or trace["missing"] or l2["read_errors"] or not l2["scopes"]:
                raise RuntimeError("Incomplete probe diagnostics")
            report.update(L1=isa, tu=trace)
        elif kind == "switch":
            report["switch"] = analyze_switches(dest / "trace.txt", 120, frames)
        (dest / "data.json").write_text(json.dumps(report, indent=2), encoding="utf8")
        print(kind, pose, mode, MODES[mode], l4["gpu_ms"], flush=True)


def extract(path):
    """Pair by event type. SYSMEM prints the end of the IB before its nested draws."""
    passes, pairs, clocks = [], set(), []
    scene, opaque, ib = None, None, None
    event = re.compile(r"^(\d+)\s+[+-]\d+: (\w+)\s*(.*)$")
    with path.open(encoding="utf8", errors="replace") as source:
        for line in source:
            match = event.match(line)
            if not match:
                continue
            stamp, name, args = match.groups()
            stamp = int(stamp)
            if name == "start_render_pass":
                scene = [] if "attachment_count=6," in args else None
                opaque = ib = None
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
                    if len(scene) != 4 or ib is None or opaque is None or "tiledRender=false" not in args:
                        # Some initial frames have no geometry. Retain their ordinal.
                        passes.append(None)
                    else:
                        passes.append((opaque, scene[0], scene[-1], ib, stamp))
                scene = None
            elif scene is not None and name == "start_draw" and not scene:
                opaque = stamp
            elif scene is not None and name == "end_draw_ib_sysmem":
                ib = stamp
            elif scene is not None and name == "end_draw":
                scene.append(stamp)
    return passes, sorted(pairs), clocks


def analyze_switches(path, warmup, frames):
    passes, pairs, clocks = extract(path)
    selected = passes[warmup:warmup + frames]
    if len(selected) != frames or any(p is None for p in selected):
        raise ValueError("Expected one four-draw SYSMEM pass per measured frame")
    if len(clocks) < frames or gpu_layers.distribution(clocks)["p50"] > 100_000:
        raise ValueError("Missing or mismatched clock control. Check indirects and driver version.")

    def overlap(draw, end):
        # Multiple later snapshots may contain the same switch. Count its intersection once.
        covered = 0
        cursor = draw
        for away, back in pairs:
            if away >= end:
                break
            if back > cursor:
                covered += max(0, min(back, end) - max(cursor, away))
                cursor = back
        return covered

    gaps, after_ib, overlaps, residuals = [], [], [], []
    opaque_gross, opaque_net = [], []
    opaque_hits = hits = long_count = short_hits = 0
    for start, stop, draw, ib, end in selected:
        if not start <= stop <= draw <= ib <= end:
            raise ValueError("Unordered render pass timestamps")
        off = overlap(start, stop)
        opaque_hits += int(off > 0)
        opaque_gross.append((stop - start) / 1e6)
        opaque_net.append((stop - start - off) / 1e6)
        covered = overlap(draw, end)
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
    return dict(frames=frames, opaque_with_switch=opaque_hits,
                opaque_gross_ms=gpu_layers.distribution(opaque_gross),
                opaque_unmatched_ms=gpu_layers.distribution(opaque_net),
                clock_error_ns=gpu_layers.distribution(clocks),
                pairs_in_trace=len(pairs), gap_ms=gpu_layers.distribution(gaps),
                after_ib_ms=gpu_layers.distribution(after_ib), long_gaps=long_count,
                long_with_switch=hits, short_with_switch=short_hits,
                long_overlap_ms=gpu_layers.distribution(overlaps),
                long_unmatched_ms=gpu_layers.distribution(residuals))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--pose", type=int, default=0, choices=range(120), metavar="SECOND")
    parser.add_argument("--frames", type=int, default=480)
    parser.add_argument("--kind", choices=("timing", "diagnostic", "switch"), default="timing")
    parser.add_argument("--modes", nargs="+", type=int, choices=range(len(MODES)), default=[0])
    args = parser.parse_args()
    if not 180 <= args.frames <= 3600:
        parser.error("Use 180 to 3600 measured frames")
    if args.kind == "switch" and args.modes != [0]:
        parser.error("Record switches with reference shading")
    args.out.mkdir(parents=True)
    device = Probe(args.serial)
    for i, mode in enumerate(args.modes):
        device.capture(args.out / f"{i:02d}_{mode}", mode, args.kind, args.pose, args.frames)


if __name__ == "__main__":
    main()
