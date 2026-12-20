"""Bake a periodic eye and look-at spline at constant world-space speed."""
import math
import struct
import sys
from bisect import bisect_right
from pathlib import Path

SAMPLES = 120 * 60


def spline(keys, t):
    i = math.floor(t)
    u = t - i
    points = (keys[j % len(keys)] for j in range(i - 1, i + 3))
    return tuple(b + 0.5 * u * ((c - a) + u * ((2*a - 5*b + 4*c - d)
                 + u * (3*(b - c) + d - a))) for a, b, c, d in zip(*points))


def bake(path):
    keys = [tuple(map(float, row.split())) for row in path.read_text().splitlines()
            if row.strip() and not row.lstrip().startswith("#")]
    if len(keys) < 4 or any(len(k) != 6 or not all(map(math.isfinite, k)) for k in keys):
        raise ValueError("Expected at least four eye/target pairs")
    lengths = [0.0]
    previous = keys[0][:3]
    steps = 256
    for i in range(1, len(keys) * steps + 1):
        eye = spline(keys, i / steps)[:3]
        lengths.append(lengths[-1] + math.dist(previous, eye))
        previous = eye
    if not lengths[-1]:
        raise ValueError("Stationary camera")
    for frame in range(SAMPLES):
        distance = frame * lengths[-1] / SAMPLES
        i = bisect_right(lengths, distance) - 1
        u = (distance - lengths[i]) / (lengths[i + 1] - lengths[i])
        x, y, z, tx, ty, tz = spline(keys, (i + u) / steps)
        horizontal = math.hypot(tx - x, tz - z)
        if horizontal < 0.01:
            raise ValueError(f"Undefined camera yaw at sample {frame}")
        yield (x, y, z, math.degrees(math.atan2(tz-z, tx-x)),
               math.degrees(math.atan2(ty-y, horizontal)))


if __name__ == "__main__":
    data = b"".join(struct.pack("<5f", *pose) for pose in bake(Path(sys.argv[1])))
    Path(sys.argv[2]).write_bytes(data)
