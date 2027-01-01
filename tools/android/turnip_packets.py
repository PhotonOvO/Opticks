"""Join recorded Turnip wait/cache packets to the M60 frame and pass clocks."""
import argparse
import csv
import json
import math
import re
from pathlib import Path

from gpu_layers import distribution
from opaque_probe import extract, slowest_frames


# Query pairs 0..33 in the M60 renderer. The last slot is outside pass markers.
PASSES = ("DepthPrepass", "DepthPyramid", "Culling", "VisibilitySortPass",
          "ClusteredLightCulling", "GlobalSDFPass", "FlaxDDGIPass", "CSMShadow",
          "ShadowAtlas", "TileDeferred", "AOPass", "ForwardPass", "TAAResolvePass",
          "BloomPrefilter", "BloomDownsample", "FinalColor", "Present")
SLOTS = PASSES + ("outer",)
FIELDS = ("begin", "end", "calls", "global", "images", "buffers", "broad", "wfi",
          "stamp", "flush", "me", "mem", "clean", "inv", "cleanC", "cleanD",
          "invC", "invD", "descriptors", "cond")
COUNTERS = FIELDS[2:] + ("other",)


def decode(args):
    matches = re.findall(r"\bp13data=([^, ]*)", args)
    if len(matches) != 1 or not matches[0].endswith("/"):
        raise ValueError("Expected one complete p13data record")
    groups = matches[0][:-1].split("/")
    if len(groups) != len(SLOTS):
        raise ValueError("Wrong Turnip packet slot count")
    scopes = {}
    for name, group in zip(SLOTS, groups):
        words = group.split(".")
        if len(words) != len(FIELDS) or not all(word.isdecimal() for word in words):
            raise ValueError(f"Invalid packet fields in {name}")
        row = dict(zip(FIELDS, map(int, words)))
        if not row.pop("begin") == row.pop("end") == int(name != "outer"):
            raise ValueError(f"Missing or repeated pass markers in {name}")
        row["other"] = row["wfi"] - row["stamp"] - row["flush"]
        if row["other"] < 0 or row["cond"] > row["flush"] or row["broad"] > row["images"]:
            raise ValueError(f"Inconsistent packet subtotals in {name}")
        scopes[name] = row
    return scopes


def command_rows(trace, warmup, last):
    """Count scene passes before inspecting payloads. Never renumber after a bad record."""
    start = None
    ordinal = scenes = 0
    rows = {}

    def observe(stamp, event, args):
        nonlocal start, ordinal, scenes
        if len(rows) == last - warmup:
            return
        if event == "start_cmd_buffer":
            if start is not None:
                raise ValueError("Nested command buffers")
            start, scenes = stamp, 0
        elif event == "start_render_pass" and "attachment_count=6," in args:
            if start is None or scenes:
                raise ValueError("Unpaired or ambiguous scene")
            ordinal += 1
            scenes += 1
        elif event == "end_cmd_buffer":
            if scenes and warmup < ordinal <= last:
                rows[ordinal] = ((stamp - start) / 1e6, decode(args))
            start, scenes = None, 0

    extract(trace, on_event=observe)
    if len(rows) != last - warmup:
        raise ValueError("Incomplete primary command sequence")
    return rows


def timings(log, warmup, last):
    text = log.read_text(encoding="utf8")
    gpu = {}
    passes = {fid: {} for fid in range(warmup + 1, last + 1)}
    for key, value in re.findall(r"frame_id=(\d+) gpu_span_ms=(\S+)", text):
        fid = int(key)
        if 1 <= fid <= last:
            if fid in gpu:
                raise ValueError(f"Duplicate GPU timing for frame {fid}")
            gpu[fid] = float(value)
    if len(gpu) != last or any(not math.isfinite(ms) or ms <= 0 for ms in gpu.values()):
        raise ValueError("Incomplete or invalid GPU span sequence")
    for key, name, value in re.findall(r"^pass_gpu\t(\d+)\t(\w+)\t(\S+)", text, re.M):
        fid = int(key)
        if fid in passes:
            ms = float(value)
            if name in passes[fid] or not 0 <= ms <= gpu[fid] + .0001:
                raise ValueError(f"Duplicate or invalid {name} time for frame {fid}")
            passes[fid][name] = ms
    for fid, row in passes.items():
        if tuple(row) != PASSES:
            raise ValueError(f"Unexpected M60 pass order in frame {fid}")
    return gpu, passes


def analyze(folder, warmup, frames):
    if warmup < 0 or frames <= 0:
        raise ValueError("Expected nonnegative warmup and positive frame count")
    last = warmup + frames
    gpu, passes = timings(folder / "frame.log", warmup, last)
    commands = command_rows(folder / "trace.txt", warmup, last)
    totals, scopes = [], []
    for fid, (duration, slots) in commands.items():
        # The command includes setup and teardown around the GPU timestamps.
        # A mismatched clock often indicates a lost frame in the trace.
        if duration + .0001 < gpu[fid] or duration - gpu[fid] > .25:
            raise ValueError(f"Command/frame clock mismatch at {fid}")
        total = {k: sum(row[k] for row in slots.values()) for k in COUNTERS}
        totals.append(dict(frame=fid, gpu_ms=gpu[fid], cmd_ms=duration, **total))
        for name, row in slots.items():
            scopes.append(dict(frame=fid, scope=name, pass_ms=passes[fid].get(name), **row))

    slow = {row["frame"] for row in slowest_frames(totals)}
    for rows in (totals, scopes):
        for row in rows:
            row["slow"] = int(row["frame"] in slow)

    def stats(rows):
        return {key: distribution(row[key] for row in rows) for key in COUNTERS}

    def summarize(rows):
        return {"all": stats(rows), "slow": stats([row for row in rows if row["slow"]])}

    summary = dict(warmup=warmup, frames=frames, gpu_ms=distribution(r["gpu_ms"] for r in totals),
                   packets=summarize(totals),
                   scopes={name: summarize(scopes[i::len(SLOTS)]) for i, name in enumerate(SLOTS)})
    return totals, scopes, summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--warmup", type=int, default=120)
    parser.add_argument("--frames", type=int, required=True)
    args = parser.parse_args()
    totals, scopes, summary = analyze(args.folder, args.warmup, args.frames)
    for name, rows in (("packet_frames", totals), ("packet_scopes", scopes)):
        with (args.folder / (name + ".csv")).open("w", newline="", encoding="utf8") as out:
            writer = csv.DictWriter(out, fieldnames=list(rows[0]))
            writer.writeheader()
            writer.writerows(rows)
    (args.folder / "packets.json").write_text(json.dumps(summary, indent=2), encoding="utf8")
    print(json.dumps(summary["gpu_ms"]))


if __name__ == "__main__":
    main()
