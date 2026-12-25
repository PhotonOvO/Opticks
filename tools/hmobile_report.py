"""Check a single HMobileSoak CSV using actual presented intervals."""
import argparse
import csv
import math
from bisect import bisect_left


def p99(values):
    return sorted(values)[math.ceil(len(values) * .99) - 1] if values else None


def report(path):
    times, gpu, cpu, memory, thermal = [], [], [], [], []
    serials = set()
    extents = set()
    modes = set()
    builds = refits = uploaded = traces = resolved = 0
    with open(path, encoding="utf-8", newline="") as stream:
        for row in csv.DictReader(stream):
            t, ms, span, mib = (float(row[k]) for k in
                               ("present_s", "record_ms", "gpu_span_ms", "footprint_mib"))
            if not all(map(math.isfinite, (t, ms, span, mib))) or (times and t <= times[-1]):
                raise ValueError("Invalid or out-of-order telemetry")
            times.append(t)
            cpu.append(ms)
            memory.append(mib)
            thermal.append(int(row["thermal"]))
            modes.add(tuple(int(row[k]) for k in ("tile", "metalfx", "dynamic", "motion_node")))
            builds += int(row["tlas_builds"])
            refits += int(row["tlas_refits"])
            uploaded += int(row["rt_instance_bytes"])
            traces += int(row["probe_trace"])
            resolved += int(row["metalfx_written"])
            extents.add(tuple(int(row[k]) for k in
                              ("render_width", "render_height", "display_width", "display_height")))
            serial = int(row["profile_serial"])
            if span > 0 and serial > 0 and serial not in serials:
                serials.add(serial)
                gpu.append(span)
    if len(times) < 2:
        raise ValueError("No measurable presentation intervals")
    dt = [b - a for a, b in zip(times, times[1:])]
    elapsed = times[-1] - times[0]
    tail = min(len(times)-2, bisect_left(times, times[-1]-600))
    worst = sorted(dt, reverse=True)[:math.ceil(.01 * len(dt))]
    fps = len(dt) / elapsed
    low = len(worst) / sum(worst)
    end_fps = (len(dt)-tail) / (times[-1]-times[tail])
    slow = sum(d > 1/30 + 1e-6 for d in dt) / len(dt)
    coverage = len(gpu) / len(times)
    if len(modes) != 1:
        raise ValueError("Multiple configurations in one run")
    tile, metalfx, dynamic, node = modes.pop()
    print(f"Tile {tile}, MetalFX {metalfx}, adaptive {dynamic}, node {node}, "
          f"DDGI dispatch {traces/len(times):.2%}, MetalFX writes {resolved}")
    print(f"TLAS builds {builds}, refits {refits}, instance uploads {uploaded} bytes")
    print("Internal and display extents:", sorted(extents)[:8])
    print(f"{elapsed:.3f}s, {len(dt)} intervals, avg {fps:.3f}, last 10 min {end_fps:.3f}, "
          f"1% low {low:.3f}, >33.33 ms {slow:.4%}")
    print(f"GPU span P99 {p99(gpu)} ms ({coverage:.2%} coverage), "
          f"record P99 {p99(cpu):.3f} ms, thermal max {max(thermal)}, "
          f"footprint peak {max(memory):.1f} MiB, change {memory[-1]-memory[0]:+.1f} MiB")
    checks = {
        "duration": elapsed >= 3600,
        "ddgi": traces >= .99 * len(times),
        "reconstruction": resolved == metalfx * len(times),
        "tlas": builds == 1 and (refits == 0 if node < 0 else refits >= .95 * len(times)),
        "resolution": all(w > 0 and h > 0 and x >= .55*w-1 and y >= .55*h-1
                          for x, y, w, h in extents),
        "average": fps >= 59.5,
        "tail": end_fps >= 59.5,
        "low": low >= 58,
        "stalls": slow < .0001,
        "thermal": min(thermal) >= 0 and max(thermal) < 3,
        "gpu": coverage >= .99 and p99(gpu) <= 16,
        "memory": min(memory) > 0 and max(memory) <= 2048,
    }
    failures = [key for key, ok in checks.items() if not ok]
    print("FAIL: " + ", ".join(failures) if failures else "PASS (numeric checks only)")
    return int(bool(failures))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv")
    args = parser.parse_args()
    try:
        raise SystemExit(report(args.csv))
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.error(str(error))
