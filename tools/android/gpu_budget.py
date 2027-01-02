"""Find per-unit break-even costs from a single ordered GPU timing capture."""

import argparse
import csv
import json
import math
from pathlib import Path


def read_samples(path, weight=None):
    """Keep observed zero work. A missing frame or unknown weight is not zero."""
    samples = []
    previous = None
    with path.open(encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        fields = reader.fieldnames or []
        required = {"frame", "gpu_ms"}
        if weight:
            required.add(weight)
        if len(fields) != len(set(fields)) or not required.issubset(fields):
            raise ValueError("Missing or duplicate frame, GPU or workload columns")
        for row in reader:
            try:
                frame = int(row["frame"])
                pair = (float(row["gpu_ms"]), float(row[weight]) if weight else 1.)
            except (TypeError, ValueError) as exc:
                raise ValueError(f"Invalid sample at line {reader.line_num}") from exc
            if frame < 0 or (previous is not None and frame != previous + 1):
                raise ValueError(f"Expected consecutive frames at line {reader.line_num}")
            previous = frame
            samples.append(pair)
    return samples


def budget(samples, gain_ms=0.1, overhead_ms=0., limit_ms=1000 / 60):
    """Invert the empirical percentile of time + overhead +/- rate * weight.

    Rates are constant across frames. This is sensitivity analysis with unchanged
    clocks and scheduling, not a GPU speed prediction or a measured speedup.
    """
    if (not all(math.isfinite(x) for x in (gain_ms, overhead_ms, limit_ms))
            or gain_ms < 0 or overhead_ms < 0 or limit_ms <= 0):
        raise ValueError("Expected nonnegative gain and overhead, and a positive limit")
    pairs = list(samples)
    if not pairs or any(not math.isfinite(t) or not math.isfinite(w) or t <= 0 or w < 0
                        for t, w in pairs):
        raise ValueError("Expected positive frame times and nonnegative weights")
    times = sorted(t for t, _ in pairs)
    n = len(times)
    added = sorted((limit_ms - overhead_ms - t) / w for t, w in pairs if w > 0)
    fixed_ok = sum(w == 0 and t + overhead_ms <= limit_ms for t, w in pairs)
    report = dict(frames=n, active=len(added), gain_ms=gain_ms, overhead_ms=overhead_ms,
                  limit_ms=limit_ms, over_limit=sum(t > limit_ms for t in times))
    for name, pct in (("p95", 95), ("p99", 99), ("max", 100)):
        rank = (pct * n + 99) // 100
        base = times[rank - 1]
        target = base - gain_ms
        # Each frame votes for the smallest saving at which it meets target.
        # Zero-weight frames can never move, even when other frames change rank.
        votes = sorted(max(0., (t + overhead_ms - target) / w)
                       if w else (0. if t + overhead_ms <= target else math.inf)
                       for t, w in pairs)
        saving = votes[rank - 1]
        feasible = target >= 0 and math.isfinite(saving)
        # To stay within the limit, at least 'needed' active frames must tolerate
        # the added cost. The remaining fixed frames cannot help.
        needed = rank - fixed_ok
        unbounded = needed <= 0
        cost = None
        if 0 < needed <= len(added) and added[-needed] >= 0:
            cost = added[-needed]
        report[name] = dict(baseline_ms=base, target_ms=target,
                            required_saving_ms_per_unit=saving if feasible else None,
                            added_cost_limit_ms_per_unit=cost,
                            added_cost_unbounded=unbounded)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path, help="One timing run with frame and gpu_ms")
    parser.add_argument("--weight", help="Nonnegative work per frame, default 1")
    parser.add_argument("--gain-ms", type=float, default=.1)
    parser.add_argument("--overhead-ms", type=float, default=0.)
    parser.add_argument("--limit-ms", type=float, default=1000 / 60)
    args = parser.parse_args()
    try:
        samples = read_samples(args.csv, args.weight)
        result = budget(samples, args.gain_ms, args.overhead_ms, args.limit_ms)
    except (OSError, ValueError, csv.Error) as exc:
        parser.error(str(exc))
    print(json.dumps(dict(source=str(args.csv), weight=args.weight, **result),
                     allow_nan=False, indent=2))


if __name__ == "__main__":
    main()
