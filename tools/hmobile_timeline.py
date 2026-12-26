"""Correlate HMobile GPU snapshots with presentation time, without assuming zero readback lag."""
import argparse
import csv
import math
import statistics
from pathlib import Path


def timeline(path, output, *, frame_slots=3):
    with path.open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    times = [float(r["present_s"]) for r in rows]
    if len(times) < 2 or any(b <= a for a, b in zip(times, times[1:])):
        raise ValueError("Expected increasing presentation times")
    samples = {}
    for index, row in enumerate(rows):
        serial = int(row["profile_serial"])
        if serial > 0 and float(row["gpu_span_ms"]) > 0:
            samples.setdefault(serial, (index, row))
    # MetalDevice creates a 3-slot swapchain. PassProfiler reads a slot at
    # its next use. UIKit can discard drawables before the first presentation,
    # so serial 1 need not belong to the first CSV row.
    if frame_slots < 1:
        raise ValueError("Expected a positive frame ring size")
    offsets = {serial - 1 + frame_slots - i for serial, (i, _) in samples.items()}
    aligned = (all(int(r["dropped_total"]) == 0 for r in rows)
               and len(offsets) == 1 and min(offsets) >= 0)
    issued = {}
    if "issued" in rows[0]:
        for i, row in enumerate(rows):
            number = int(row["issued"])
            if number <= 0 or (i and number <= int(rows[i-1]["issued"])):
                raise ValueError("Expected increasing submission numbers")
            issued[number] = i
    data = []
    for serial, (index, row) in samples.items():
        if issued:
            # The profiler resolves when the recording slot is reused. If the
            # original drawable was discarded it has no presentation time.
            source = issued.get(serial) if int(row["issued"]) - serial == frame_slots else None
        else:
            source = index - frame_slots if aligned and index >= frame_slots else None
        origin = index if source is None else source
        data.append(dict(seconds=round(times[origin]-times[0], 6),
                         observed_s=round(times[index]-times[0], 6),
                         serial=serial, lag_frames=frame_slots if source is not None else "",
                         basis="observation" if source is None else ("issued" if issued else "slot"),
                         **{k: float(row[k]) for k in ("gpu_span_ms", "tile_gpu_ms", "ddgi_gpu_ms")},
                         **{k: float(rows[origin][k]) for k in ("record_ms", "thermal", "footprint_mib")}))
    if not data:
        raise ValueError("No valid GPU samples")
    threshold = sorted(x["gpu_span_ms"] for x in data)[math.ceil(.99*len(data))-1]
    with output.open("x", newline="") as stream:
        writer = csv.DictWriter(stream, [*data[0], "tail"])
        writer.writeheader()
        writer.writerows(dict(x, tail=int(x["gpu_span_ms"] >= threshold)) for x in data)
    print("time basis:", sorted({r["basis"] for r in data}), len(data), "/", len(rows))
    print("median span/tile/ddgi/record/thermal/MiB; count; range seconds")
    elapsed = times[-1]-times[0]
    for label, group in (("first", [r for r in data if r["seconds"] < 5]),
                         ("last", [r for r in data if r["seconds"] >= elapsed-5]),
                         ("tail", [r for r in data if r["gpu_span_ms"] >= threshold])):
        if group:
            print(label, *(round(statistics.median(r[k] for r in group), 3)
                           for k in ("gpu_span_ms", "tile_gpu_ms", "ddgi_gpu_ms", "record_ms",
                                     "thermal", "footprint_mib")), len(group),
                  min(r["seconds"] for r in group), max(r["seconds"] for r in group))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    timeline(args.csv, args.output)
