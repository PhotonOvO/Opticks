"""Audit HMobileSoak --meter playback, using the two raw 8-bit Y streams.

python3 tools/bistro_tour_luma.py run/hmobile.csv --detail run/luma.bin --overview run/overview.bin
The overview covers every displayed playback frame. Detail covers the first
500 camera seconds, including the first tour wrap. Use --detail alone while
a longer soak is still running. Requires NumPy, and OpenCV for --detail.
"""

import argparse
import csv
from pathlib import Path

import numpy as np


def playback(path):
    with path.open(newline="") as source:
        reader = csv.reader(source)
        head = next(reader)
        play = head.index("playback")
        indices = [head.index(k) for k in ("present_s", "animation_s", "exposure")]
        rows = np.asarray([[float(row[i]) for i in indices] for row in reader if row[play] == "1"])
    if len(rows) < 3 or not np.isfinite(rows).all():
        raise ValueError("Insufficient or invalid playback data")
    time, phase, exposure = rows.T
    if (np.diff(time) <= 0).any() or (np.diff(phase) <= 0).any() or (exposure <= 0).any():
        raise ValueError("Invalid exposure or non-monotonic playback")
    return time - time[0], phase, np.log2(exposure)


def frames(path, count, height, width):
    size = path.stat().st_size
    if size != count * height * width:
        raise ValueError(f"{path}: expected {count} frames, found {size / height / width:g}")
    return np.memmap(path, dtype=np.uint8, mode="r", shape=(count, height, width))


def describe(label, values, time, phase):
    k = values.argmax()
    print(f"{label:36} p99 {np.percentile(values, 99):.5f}  max {values[k]:.5f}"
          f"  elapsed {time[k]:.3f}s  pose {phase[k] % 480:.3f}s")


def reversal(a, b):
    """Only retain the smaller amplitude of opposite consecutive steps."""
    return np.maximum(0, np.maximum(np.minimum(a, -b), np.minimum(-a, b)))


def overview(images, time, phase):
    mean = images.mean(axis=(1, 2))
    step = np.diff(mean)
    describe("Frame mean absolute step (Y)", abs(step), time[1:], phase[1:])
    peak = reversal(step[:-1], step[1:])
    describe("Frame mean reversal (Y)", peak, time[1:-1], phase[1:-1])
    # Keep moving silhouettes in this first screen. Review candidates in
    # context, since a pan or an occlusion can also trigger this metric.
    region = np.zeros(len(time) - 2)
    for i in range(0, len(region), 2048):
        d = np.diff(images[i:i + 2050].astype(np.int16), axis=0)
        r = reversal(d[:-1], d[1:])
        region[i:i + len(r)] = (r > 8).mean(axis=(1, 2)) * 100
    describe("Cells reversing >8 Y (%)", region, time[1:-1], phase[1:-1])
    print("Mean steps >2 Y", (abs(step) > 2).sum(), "reversals >1 Y", (peak > 1).sum(),
          "frames with >5% cells reversing", (region > 5).sum())
    for t in np.arange(480, phase[-1], 480):
        print(f"Loop {t:.0f}s ±1s, max step {abs(step[abs(phase[1:] - t) < 1]).max():.4f} Y")


def detail(images, time, phase):
    import cv2

    cv2.setNumThreads(1)
    h, w = images.shape[1:]
    y, x = np.indices((h, w), np.float32)
    inside = (x >= 2) & (x < w - 2) & (y >= 2) & (y < h - 2)

    def smooth(image):
        return (cv2.dilate(image, None) - cv2.erode(image, None)) < 15

    histogram = np.zeros(511, dtype=np.int64)
    # Count half-level residuals exactly. Occlusions and textured edges
    # are excluded here, so retain the unmasked overview as well.
    stats = np.zeros((len(images) - 2, 4))
    for i in range(1, len(images) - 1):
        mid = images[i]
        valid = inside & smooth(mid)
        neighbors = []
        for j in (i - 1, i + 1):
            flow = cv2.calcOpticalFlowFarneback(mid, images[j], None, .5, 3, 13, 3, 5, 1.2, 0)
            u, v = x + flow[:, :, 0], y + flow[:, :, 1]
            warped = cv2.remap(images[j], u, v, cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)
            valid &= (u > 1) & (u < w - 2) & (v > 1) & (v < h - 2) & smooth(warped)
            neighbors.append(warped)
        a, b = (mid[valid].astype(np.int16) - p[valid] for p in neighbors)
        residual = np.abs(a + b)
        histogram += np.bincount(residual, minlength=511)
        stats[i-1] = [len(a), (np.abs(a) > 8).sum(), (reversal(a, -b) > 8).sum(), residual.sum() / 2]
    total = histogram.sum()
    if not total:
        raise ValueError("No smooth samples to compare")
    p99 = np.searchsorted(histogram.cumsum(), .99 * total) / 2
    print(f"Smooth aligned samples {total} ({100 * total / (len(stats) * h * w):.2f}%)"
          f"  mean residual {stats[:,3].sum() / total:.4f} Y  p99 {p99:.2f} Y"
          f"  >8 Y {100 * histogram[17:].sum() / total:.6f}%")
    for n, label in [(1, "Aligned steps >8 Y (cells)"), (2, "Aligned reversals >8 Y (cells)")]:
        describe(label, stats[:, n], time[1:-1], phase[1:-1])
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path)
    parser.add_argument("--overview", type=Path)
    parser.add_argument("--detail", type=Path)
    parser.add_argument("--save-detail", type=Path, help="Write per-frame counts as a NumPy array")
    args = parser.parse_args()
    if not (args.overview or args.detail) or (args.save_detail and not args.detail):
        parser.error("Supply --overview and/or --detail. Saving detail requires --detail.")
    time, phase, ev = playback(args.csv)
    print(f"Playback {len(time)} frames over {time[-1]:.3f}s")
    describe("Absolute exposure step (EV)", abs(np.diff(ev)), time[1:], phase[1:])
    if args.overview:
        overview(frames(args.overview, len(time), 18, 32), time, phase)
    if args.detail:
        n = np.count_nonzero(phase < 500)
        if n < 3:
            raise ValueError("Not enough detail samples")
        stats = detail(frames(args.detail, n, 72, 128), time[:n], phase[:n])
        if args.save_detail:
            np.save(args.save_detail, stats)


if __name__ == "__main__":
    main()
