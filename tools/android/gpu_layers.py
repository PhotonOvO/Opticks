"""Summarize separate Opticks Android compilation, workload, driver and timing runs."""
import argparse
import json
import math
import re
import statistics
from collections import Counter, defaultdict
from pathlib import Path

import sdpcli


def distribution(values):
    ordered = sorted(values)
    n = len(ordered)
    if not n:
        return {"n": 0}
    return dict(n=n, mean=statistics.fmean(ordered), p50=statistics.median(ordered),
                p95=ordered[math.ceil(0.95*n)-1], p99=ordered[math.ceil(0.99*n)-1])


def compile_stats(index):
    """Turnip writes the executable's BLAKE3 in the IR3 assembly header."""
    executables, stages, modules, errors = {}, {}, {}, []
    device = None
    with index.open(encoding="utf-8") as stream:
        for line in stream:
            row = line.rstrip("\n").split("\t")
            tag = row[0]
            if tag == "device":
                device = row[1:]
            elif tag == "module":
                modules[row[1]] = row[3]
            elif tag == "stage":
                stages[row[1], row[3]] = (modules.get(row[4]), row[5])
            elif tag == "exe":
                module, entry = stages.get((row[2], row[4]), (None, None))
                executables[row[1]] = dict(pipeline=int(row[2]), module=module, entry=entry, stage=row[6],
                                           subgroup=int(row[5]), stats={})
            elif tag == "stat":
                value = None
                if row[4] != "unknown":
                    value = float(row[4]) if row[3] == "3" else int(row[4])
                    if not math.isfinite(value):
                        value = None
                executables[row[1]]["stats"][row[2]] = value
            elif tag == "ir" and row[3] == "IR3 Assembly":
                filename = row[6]
                if not re.fullmatch(r"p\d+-e\d+-\d+\.txt", filename):
                    raise ValueError("Unexpected IR3 filename")
                with (index.parent / filename).open(encoding="utf-8", errors="replace") as ir:
                    match = re.search(r"blake3 ([a-f0-9]{64})", ir.readline())
                if match:
                    executables[row[1]].update(digest=match[1], assembly=filename)
            elif tag == "error":
                errors.append(row[1:])
    return dict(device=device, executables=executables, errors=errors)


WORKLOAD_FIELDS = ("ia_vertices", "ia_primitives", "vs", "clip_in", "clip_out", "fs", "cs")


def workload_rows(text):
    pattern = (r"workload=(\d+) scope=(\S+) ia_vertices=(\d+) ia_primitives=(\d+) "
               r"vs=(\d+) clip_in=(\d+) clip_out=(\d+) fs=(\d+) cs=(\d+)")
    for row in re.finditer(pattern, text):
        fid, scope, *counts = row.groups()
        yield int(fid), scope, dict(zip(WORKLOAD_FIELDS, map(int, counts), strict=True))


def frame_stats(path, warmup, frames):
    text = path.read_text(encoding="utf-8", errors="replace")
    gpu, present, work = {}, {}, defaultdict(dict)
    passes = defaultdict(dict)
    def window(fid):
        return warmup < fid <= warmup + frames
    for fid, ms in re.findall(r"frame_id=(\d+) gpu_span_ms=([\d.]+)", text):
        if window(int(fid)):
            if int(fid) in gpu:
                raise ValueError(f"Duplicate GPU frame {fid}")
            gpu[int(fid)] = float(ms)
    if len(gpu) != frames:
        raise ValueError(f"Missing GPU frames, found {len(gpu)} of {frames}")
    for fid, stamp in re.findall(r"present_id=(\d+) actual_ns=(\d+)", text):
        if int(stamp):
            present[int(fid)] = int(stamp)
    intervals = [(present[i] - present[i-1])/1e6 for i in gpu if i in present and i-1 in present]
    if any(value <= 0 for value in intervals):
        raise ValueError("Invalid present order")
    for fid, name, ms in re.findall(r"pass_gpu\t(\d+)\t([^\t\n]+)\t([\d.]+)", text):
        if int(fid) in gpu:
            passes[name][int(fid)] = float(ms)
    for fid, scope, counts in workload_rows(text):
        if fid in gpu:
            work[scope][fid] = counts
    stats = re.findall(r"pipeline_statistics=(\d+) period=(\d+)", text)
    period = int(stats[-1][1]) if stats else 0
    expected = sum(i % period == 17 % period for i in gpu) if period else 0
    layers2 = dict(enabled=bool(stats and stats[-1][0] == "1" and period),
                   period=period, expected=expected,
                   read_errors=sum(window(int(i)) for i in re.findall(r"workload_unavailable=(\d+)", text)),
                   scopes={k: {n: distribution(v[n] for v in data.values()) for n in WORKLOAD_FIELDS}
                           for k, data in work.items()})
    gpu95 = distribution(gpu.values())["p95"]
    tail = [i for i in gpu if gpu[i] >= gpu95]
    # A single static-shadow redraw can disappear even from P99. Retain
    # same-frame pass times, without assigning causality or filling data gaps.
    worst = sorted(gpu, key=lambda i: (-gpu[i], i))[:10]
    peaks = [dict(frame_id=i, gpu_ms=gpu[i],
                  present_ms=(present[i] - present[i-1])/1e6 if i in present and i-1 in present else None,
                  pass_ms={name: samples[i] for name, samples in passes.items() if i in samples})
             for i in worst]
    layers4 = dict(gpu_ms=distribution(gpu.values()), present_ms=distribution(intervals),
                   slowest_frames=peaks,
                   missing_intervals=len(gpu)-len(intervals),
                   gpu_over_budget=sum(t > 1000/60 for t in gpu.values()),
                   present_over_25ms=sum(t > 25 for t in intervals),
                   pass_ms={k: distribution(v.values()) for k, v in passes.items()},
                   pass_at_slow_frames_ms={k: distribution(v[i] for i in tail if i in v)
                                           for k, v in passes.items()})
    return layers2, layers4


def trace_stats(path, executables, warmup, frames):
    """Use paired GPU timestamps. Trace print order is not chronological."""
    ids = defaultdict(list)
    for key, exe in executables.items():
        if exe.get("digest"):
            ids[exe["digest"]].append(key)
    events = re.compile(r"^(\d+)\s+[+-]\d+: (start|end)_(\w+)\s*(.*)$")
    t = defaultdict(list)
    matched, pending, counts = defaultdict(set), {}, Counter()
    render = None
    modes, reasons, layouts, lrz = Counter(), Counter(), Counter(), Counter()
    lrz_draws, lrz_states, draw_orders = Counter(), Counter(), Counter()
    paths = defaultdict(lambda: defaultdict(list))
    cb_reasons = defaultdict(Counter)
    completed = 0
    rows = []

    def flush():
        nonlocal completed
        # Only a completed main render pass identifies a scene frame. The
        # initialization command buffers also contain compute dispatches.
        main = [row for row in rows if row[0] == "main_render_pass"]
        if len(main) != 1:
            return
        completed += 1
        if not warmup < completed <= warmup + frames:
            return
        start, info = main[0][2:]
        mode = {"true": "GMEM", "false": "SYSMEM"}.get(info.get("tiledRender"), "unknown")
        modes[mode] += 1
        reasons[info.get("forceRenderModeReason") or "auto"] += 1
        layouts[f"{start.get('width')}x{start.get('height')} ubwc={start.get('ubwc')}"] += 1
        lrz[info.get("lrzDisableReason") or "none"] += 1
        if info.get("lrzDisableReason") and "lrzDisabledAtDraw" in info:
            lrz_draws[info["lrzDisabledAtDraw"]] += 1
        if info.get("lrzStatus"):
            lrz_states[info["lrzStatus"]] += 1
        counts[info.get("drawCount", "?")] += 1
        # GMEM can replay individual draws per tile. Only show an unambiguous
        # single SYSMEM sequence, sorted by GPU timestamp rather than log order.
        draws = start.get("draws", [])
        # One GMEM draw can appear in binning and again in multiple tiles.
        # Count observed events in this render pass, never infer them from the
        # configured number of bins or mix them with an untiled frame.
        count = info.get("drawCount", "")
        path_key = (mode, int(count) if count.isdecimal() else None,
                    info.get("forceRenderModeReason") or "auto")
        group = paths[path_key]
        # Vertex/primitive queries can inhibit concurrent binning on Turnip.
        # An empty reason by itself does not prove that binning overlapped.
        cb_reason = start.get("cbDisableReason", "unreported") or "unspecified"
        cb_reasons[path_key][cb_reason] += 1
        group["draw_events"].append(len(draws))
        group["binning_passes"].append(start.get("binning_ib", 0))
        group["tile_passes"].append(start.get("draw_ib_gmem", 0))
        group["render_pass_ms"].append(main[0][1])
        if mode == "SYSMEM" and draws and str(len(draws)) == info.get("drawCount"):
            draw_orders[" → ".join(key for _, key in sorted(draws))] += 1
        for key, duration, digest, vertex in rows:
            t[key].append(duration)
            if key == "main_render_pass":
                continue
            if digest:
                matched[key].update(ids.get(digest, []))
            if vertex:
                pipelines = {executables[i]["pipeline"] for i in ids.get(digest, [])}
                matched[key + ".VS"].update(
                    i for i in ids.get(vertex, []) if executables[i]["stage"] == "VS"
                    and executables[i]["pipeline"] in pipelines)

    with path.open(encoding="utf-8", errors="replace") as stream:
        for line in stream:
            event = events.match(line)
            if not event:
                continue
            stamp, action, name, args = event.groups()
            if name not in ("render_pass", "draw", "compute", "binning_ib", "concurrent_binning_ib",
                            "concurrent_binning_barrier", "draw_ib_gmem",
                            "draw_ib_sysmem", "gmem_load", "gmem_store", "cmd_buffer"):
                continue
            info = dict(re.findall(r"(\w+)=([^,\n]*)", args))
            if action == "start":
                if name == "cmd_buffer":
                    pending.clear()
                    rows.clear()
                    render = None
                pending[name] = (int(stamp), info)
                if name == "render_pass":
                    render = info if info.get("attachment_count") == "6" else None
                continue
            if name not in pending:
                continue
            begin, start = pending.pop(name)
            ms = (int(stamp)-begin)/1e6
            if ms < 0:
                raise ValueError(f"Negative duration for {name}")
            if name == "cmd_buffer":
                flush()
                if completed >= warmup + frames:
                    break
                continue
            # Concurrent binning can precede start_render_pass. Retain it at
            # command-buffer scope without assigning it to a particular pass.
            if name in ("concurrent_binning_ib", "concurrent_binning_barrier"):
                rows.append((name, ms, None, None))
                continue
            if name == "compute":
                digest = start.get("cs_sha1")
                entries = {executables[i]["entry"] for i in ids.get(digest, [])}
                if len(entries) == 1 and None not in entries:
                    rows.append((next(iter(entries)), ms, digest, None))
                else:
                    rows.append((f"compute-{digest}", ms, digest, None))
                continue
            if render is None:
                continue
            if name == "draw":
                digest = start.get("fs_sha1")
                entries = {executables[i]["entry"] for i in ids.get(digest, [])}
                key = next(iter(entries)) if len(entries) == 1 else None
                key = key or f"unknown-{digest}"
                render.setdefault("draws", []).append((begin, key))
                rows.append((key, ms, digest, start.get("vs_sha1")))
            elif name == "render_pass":
                rows.append(("main_render_pass", ms, start, info))
                render = None
            else:
                if name in ("binning_ib", "draw_ib_gmem"):
                    render[name] = render.get(name, 0) + 1
                rows.append((name, ms, None, None))
    matched = {k: sorted(v) for k, v in matched.items()}
    render_paths = [dict(mode=mode, draw_count=count, reason=reason, frames=len(group["render_pass_ms"]),
                         concurrent_binning_disable_reasons=dict(cb_reasons[mode, count, reason]),
                         **{k: distribution(values) for k, values in group.items()})
                    for (mode, count, reason), group in paths.items()]
    return dict(scene_samples=sum(modes.values()), missing=frames-sum(modes.values()),
                modes=modes, mode_reasons=reasons, layout=layouts, render_paths=render_paths,
                lrz_disable=lrz, lrz_disabled_at_draw=lrz_draws, lrz_status=lrz_states,
                draw_counts=counts, draw_orders=draw_orders, shader_matches=matched,
                event_ms={k: distribution(v) for k, v in t.items()})


def analyze(index, log, trace, timing, kgsl, warmup, frames, counters=None):
    sources = dict(index=index, log=log, trace=trace, timing=timing, kgsl=kgsl, warmup=warmup, frames=frames)
    sources["counters"] = counters
    hardware = {}
    if counters:
        if (timing or log).resolve() == (counters / "frame.log").resolve():
            raise ValueError("Do not use the sdpcli run for L4 timing")
        hardware["sdpcli"] = sdpcli.summarize(counters, distribution)
        for frame_log in (log, timing, counters / "frame.log"):
            if frame_log and (config := frame_log.with_name("log.txt")).is_file():
                fixed = re.search(r"fixed_time=(-?[\d.]+)", config.read_text(encoding="utf-8"))
                if fixed and float(fixed[1]) != hardware["sdpcli"]["pose"]:
                    raise ValueError(f"Mismatched camera pose in {config}")
    l1 = compile_stats(index) if index else {}
    l2, l4 = frame_stats(log, warmup, frames)
    if timing:
        _, l4 = frame_stats(timing, warmup, frames)
    events = trace_stats(trace, l1.get("executables", {}), warmup, frames) if trace else {}
    probe = json.loads(kgsl.read_text(encoding="utf-8-sig")) if kgsl else {"status": "not_probed"}
    hardware.update(kgsl=probe, turnip=events)
    return dict(sources={k: str(v) if isinstance(v, Path) else v for k, v in sources.items() if v is not None},
                L1=l1, L2=l2, L3=hardware, L4=l4)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--index", type=Path, help="ISA capture index.tsv")
    parser.add_argument("--trace", type=Path, help="Turnip MESA_GPU_TRACES=print")
    parser.add_argument("--kgsl", type=Path, help="JSON output from the KGSL counter probe")
    parser.add_argument("--counters", type=Path, help="Directory of grouped Android sdpcli samples")
    parser.add_argument("--log", type=Path, required=True)
    parser.add_argument("--timing", type=Path, help="Separate uninstrumented frame log for L4")
    parser.add_argument("--warmup", type=int, default=120)
    parser.add_argument("--frames", type=int, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    if args.warmup < 0 or args.frames < 1:
        parser.error("Invalid frame range")
    data = analyze(args.index, args.log, args.trace, args.timing, args.kgsl, args.warmup, args.frames,
                   args.counters)
    if args.counters:
        data["pose"] = data["L3"]["sdpcli"]["pose"]
    l2, l4 = data["L2"], data["L4"]
    trace, kgsl = data["L3"]["turnip"], data["L3"]["kgsl"]
    args.out.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
    print("GPU (ms)", l4["gpu_ms"], "Present (ms)", l4["present_ms"])
    print("Workload scopes", len(l2["scopes"]), "KGSL", kgsl["status"], "Turnip modes", trace.get("modes"))


if __name__ == "__main__":
    main()
