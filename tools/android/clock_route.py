"""Bound GPU frequency on ordinary route queries. Counter runs are diagnostics only."""
import argparse
import csv
import json
import math
import re
import statistics
from bisect import bisect_left, bisect_right
from collections import Counter
from pathlib import Path

from qp_timeline import FREQ, read_samples
from route_pressure import decode_frames


class ClockReads:
    """Conservatively include every sampling interval that may overlap the CPU bounds."""

    def __init__(self, data):
        if tuple(data[0][2]) != (FREQ,):
            raise ValueError("Expected GPU frequency only")
        self.before = [row[0] for row in data]
        self.after = [row[1] for row in data]
        self.mhz = [row[2][FREQ] for row in data]

    def window(self, start, end):
        if start <= 0 or end <= start:
            raise ValueError("Invalid CPU bounds")
        info = dict(window_ms=(end - start) / 1e6, samples=0)
        if end - start > 100_000_000:
            return dict(info, clock_status="wide")
        # The first read is only a baseline. The i-th mean can cover any
        # part of [before[i-1], after[i]], including the two uncertainty bands.
        if start <= self.after[0] or end >= self.before[-1]:
            return dict(info, clock_status="outside")
        first = bisect_left(self.after, start)
        last = bisect_right(self.before, end)
        gap = max(self.after[i] - self.before[i-1] for i in range(first, last + 1))
        values = self.mhz[first:last + 1]
        info.update(reads=len(values), max_gap_ms=gap / 1e6)
        if gap > 6_000_000 or len(values) < 2:
            return dict(info, clock_status="gap")
        lo, hi = min(values), max(values)
        if lo <= 0:
            return dict(info, clock_status="invalid")
        info.update(window_min_mhz=lo, window_max_mhz=hi, window_mean_mhz=statistics.mean(values))
        if hi - lo > 3:
            return dict(info, clock_status="transition")
        return dict(info, clock_status="stable", samples=len(values))

    def median_bounds(self, start, end, gpu_ms, *, status=None):
        """Range of the median for every feasible placement of a span in the CPU window.

        The actual GPU start is unknown. Allow +/-100 us in the length and
        leave 30 us at both sample edges. This constrains a statistic of the
        readings, never the instantaneous clock or the duration of idle time.
        """
        if status is None:
            status = self.window(start, end)["clock_status"]
        if status not in ("stable", "transition"):
            return dict(median_status=status)
        nominal = round(gpu_ms * 1e6)
        shortest, longest = nominal - 100_000, nominal + 100_000
        guard = 30_000
        if shortest <= 2 * guard or shortest > end - start:
            return dict(median_status="short")
        # For each possible first fully contained reading, derive the earliest
        # and latest possible end. Enumerate all possible last readings.
        first = bisect_left(self.before, start + guard) + 1
        last = bisect_left(self.before, end - shortest + guard) + 1
        medians = []
        minimum = len(self.before)
        for i in range(first, last + 1):
            left = max(start, self.before[i-2] - guard)
            right = min(end - shortest, self.before[i-1] - guard)
            early = bisect_right(self.after, left + shortest - guard)
            late = bisect_right(self.after, min(end, right + longest) - guard)
            if early - i < 3:
                return dict(median_status="short")
            minimum = min(minimum, early - i)
            medians.extend(statistics.median(self.mhz[i:j]) for j in range(early, late + 1))
        lo, hi = min(medians), max(medians)
        return dict(median_min_mhz=lo, median_max_mhz=hi, median_min_reads=minimum,
                    median_status="bounded" if hi - lo <= 3 else "ambiguous")


def frame_bounds(text, rows):
    stamps = {"submit": {}, "complete": {}}
    for event, frame, token, ns in re.findall(r"^clock_(submit|complete) (\d+) (\d+) (\d+)$", text, re.M):
        i = int(frame)
        if i in stamps[event]:
            raise ValueError(f"Duplicate {event} at frame {i}")
        stamps[event][i] = int(token), int(ns)
    tokens = set()
    previous = 0
    for row in rows:
        i = row["frame"]
        try:
            token, begin = stamps["submit"][i]
            other, end = stamps["complete"][i]
        except KeyError as exc:
            raise ValueError(f"Missing clock bound at frame {i}") from exc
        if token != other or not token or token in tokens or begin <= previous:
            raise ValueError(f"Inconsistent submission identity at frame {i}")
        tokens.add(token)
        previous = begin
        gpu_ms = row["gpu_ms"]
        if not math.isfinite(gpu_ms) or not 0 < gpu_ms <= (end - begin) / 1e6 + 0.0001:
            raise ValueError(f"GPU span outside CPU bounds at frame {i}")
        yield token, begin, end


def analyze(folder, frames, warmup):
    if any((folder / name).exists() for name in ("trace.txt", "trace.pftrace", "isa.tar")):
        raise ValueError("Do not combine clock data with trace or ISA collection")
    path = folder / "frame.log"
    text = path.read_text(encoding="utf8")
    rows, report = decode_frames(path, text, frames, warmup)
    if report["kind"] != "timing" or "workload=" in text:
        raise ValueError("Disable pipeline statistics for clock diagnostics")
    samples = ClockReads(read_samples(folder / "qp.csv"))
    for row, (token, begin, end) in zip(rows, frame_bounds(text, rows), strict=True):
        row.update(token=token, submit_ns=begin, complete_ns=end, **samples.window(begin, end))
        row.update(samples.median_bounds(begin, end, row["gpu_ms"], status=row["clock_status"]))
    report.update(kind="clock", frames=len(rows), statuses=Counter(r["clock_status"] for r in rows),
                  medians=Counter(r["median_status"] for r in rows))
    if not (report["statuses"]["stable"] + report["statuses"]["transition"]):
        raise ValueError("No valid clock coverage. Check the sampling period and route overlap")
    return rows, report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--frames", type=int, required=True)
    parser.add_argument("--warmup", type=int, default=120)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    rows, report = analyze(args.folder, args.frames, args.warmup)
    args.out.mkdir(parents=True)
    with (args.out / "clock_frames.csv").open("x", encoding="utf8", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(dict.fromkeys(k for r in rows for k in r)))
        writer.writeheader()
        writer.writerows(rows)
    (args.out / "clock_info.json").write_text(json.dumps(report, indent=2, allow_nan=False), encoding="utf8")
    print("Clock diagnostics only", report["statuses"], report["medians"])


if __name__ == "__main__":
    main()
