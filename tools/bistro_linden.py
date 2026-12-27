"""Grow branching crowns and bake four tapered sprays from the Bistro linden's seven-leaf shoot.

Each tile represents about a metre of growth. The stem enters at the
bottom centre, so the same UVs also define an anchored wind weight.
"""

import random
import struct
from math import cos, sin
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

SOURCE = Path('resources/scene/GLTF_Bistro_ML/objects/props/natural/linden/leaves_a_diff.png')
WIDTHS = (0.30, 0.35, 0.27, 0.32)
TILES = len(WIDTHS)
PETIOLE = np.array([422, 679])
SIZE = 512


def spray(source, rng, variant):
    # Supersample the branch silhouette, including the thin secondary stems.
    n = 2 * SIZE
    branches = Image.new('RGBA', (n, n))
    pen = ImageDraw.Draw(branches)
    sprouts = []
    width = WIDTHS[variant]
    curl = rng.uniform(-0.08, 0.08)

    def stem(a, b, diameter):
        pen.line(tuple(a * n) + tuple(b * n), fill=(87, 69, 43, 255), width=round(n * diameter))

    def shoot(root, angle, length):
        # Clip by the actual extent of this shoot, keeping a transparent gutter.
        direction = np.array([sin(angle), -cos(angle)])
        side = np.array([-direction[1], direction[0]]) * rng.choice((-1, 1))
        # The petiole on the original 512x1024 texture ends at (422, 679).
        # Its leading leaf points towards (329, 136).
        frame = np.stack([side, direction], axis=1) @ np.array([[0.986, -0.169], [-0.169, -0.986]])
        frame *= length / 550
        offsets = (np.array([[x, y] for x in (32, 497) for y in (133, 862)]) - PETIOLE) @ frame.T
        limit = np.where(offsets > 0, 0.978 - root, 0.022 - root) / offsets
        frame *= min(1.0, limit.min())
        sprouts.append((root, frame, rng.uniform(0.79, 1.12)))

    start = np.array([0.5, 0.998])
    sign = 1 if variant % 2 else -1
    for j in range(8):
        t = (j + 1) / 8
        joint = np.array([0.5 + curl * t + rng.uniform(-0.022, 0.022), 0.998 - 0.72 * t])
        stem(start, joint, 0.017 - 0.012 * t)
        if j < 7:
            sign *= -1
            reach = width * (0.72 + 0.28 * sin(t * 3.14)) * rng.uniform(0.87, 1.06)
            end = joint + [reach * sign, -rng.uniform(0.083, 0.212)]
            mid = joint + (end - joint) * 0.53 + [0, rng.uniform(-0.04, 0.04)]
            stem(joint, mid, 0.008)
            stem(mid, end, 0.005)
            shoot(mid, sign * rng.uniform(0.03, 0.94), rng.uniform(0.19, 0.25))
            shoot(mid * 0.55 + joint * 0.45, sign * rng.uniform(0.92, 1.95), rng.uniform(0.19, 0.27))
            shoot(end, sign * rng.uniform(0.30, 1.48), rng.uniform(0.20, 0.28))
        start = joint
    for angle in (-0.83, 0.12, 0.97):
        shoot(start, angle, rng.uniform(0.22, 0.28))

    pixels = np.array(branches)
    rng.shuffle(sprouts)
    for root, frame, shade in sprouts:
        # Rasterize the textured shoot in local coordinates, rotating about
        # its petiole, with a little self-shading toward the base.
        center = root * n
        x0, y0 = np.maximum(0, (center - 0.48 * n).astype(int))
        x1, y1 = np.minimum(n, (center + 0.48 * n).astype(int))
        y, x = np.ogrid[y0:y1, x0:x1]
        inv = np.linalg.inv(frame * n).astype('f')
        u = (PETIOLE[0] + inv[0, 0] * (x - center[0]) + inv[0, 1] * (y - center[1])).astype(int)
        v = (PETIOLE[1] + inv[1, 0] * (x - center[0]) + inv[1, 1] * (y - center[1])).astype(int)
        a, b = np.where((u >= 0) & (u < 512) & (v >= 0) & (v < 1024))
        texels = source[v[a, b], u[a, b]]
        visible = texels[:, 3] >= 128
        rgb = texels[visible, :3] * np.array([0.82, 1.08, 0.92]) * shade * (1.0 - 0.17 * root[1])
        pixels[y0 + a[visible], x0 + b[visible], :3] = np.clip(rgb, 0, 255)
        pixels[y0 + a[visible], x0 + b[visible], 3] = 255

    samples = pixels.reshape(SIZE, 2, SIZE, 2, 4).astype('f').mean((1, 3))
    color = samples[:, :, :3] * (255 / np.maximum(samples[:, :, 3:], 1))
    # Pad the RGB of transparent texels so bilinear filtering doesn't give
    # the mipmapped leaves black rims. Keep coverage unchanged.
    covered = samples[:, :, 3] > 0
    for _ in range(6):
        for axis, step in ((1, 1), (1, -1), (0, 1), (0, -1)):
            rim = np.roll(covered, step, axis) & ~covered
            np.moveaxis(rim, axis, 0)[0 if step > 0 else -1] = False
            y, x = np.where(rim)
            color[y, x] = color[y - step * (axis == 0), x - step * (axis == 1)]
            covered |= rim
    color[~covered] = (92, 118, 52)
    samples[:, :, :3] = color
    return np.rint(samples).astype('u1')


def bake(path):
    with Image.open(SOURCE) as image:
        if image.size != (512, 1024):
            raise ValueError('Unexpected linden shoot dimensions')
        source = np.asarray(image.convert('RGBA'))
    rng = random.Random(8915)
    pixels = np.concatenate([spray(source, rng, k) for k in range(TILES)], axis=1)
    write_atlas(path, pixels)
    return pixels


def write_atlas(path, pixels):
    """Write an sRGB RGBA8 KTX2 with linear alpha and coverage-preserving mips."""
    h, w = pixels.shape[:2]
    cutoff = 0.453125
    target = np.mean(pixels[:, :, 3] >= 255 * cutoff)
    level = pixels.astype('f') / 255
    level[:, :, :3] **= 2.2
    mips = []
    while True:
        out = level.copy()
        out[:, :, :3] **= 1 / 2.2
        # Preserve the fraction above cutoff without feeding the adjusted
        # alpha back into subsequent downsampling. At the very last levels
        # there is too little spatial information for a stable percentile.
        if 8 <= len(level) < h:
            threshold = np.quantile(level[:, :, 3], 1.0 - target)
            out[:, :, 3] *= np.clip(cutoff / max(threshold, 0.01), 0.85, 1.36)
        mips.append(np.rint(255 * np.clip(out, 0, 1)).astype('u1').tobytes())
        if level.shape[:2] == (1, 1):
            break
        for axis in (0, 1):
            if level.shape[axis] > 1:
                pairs = np.moveaxis(level, axis, 0)
                level = np.moveaxis(0.5 * (pairs[::2] + pairs[1::2]), 0, axis)

    # KHR_DF_MODEL_RGBSDA, BT.709, sRGB. Alpha is linear.
    dfd = struct.pack('<I2I4B4B8B', 92, 0, (88 << 16) | 2, 1, 1, 2, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0)
    for index, channel in enumerate((0, 1, 2, 0x1F)):
        dfd += struct.pack('<HBBIII', index * 8, 7, channel, 0, 0, 255)
    count = len(mips)
    header = b'\xabKTX 20\xbb\r\n\x1a\n' + struct.pack(
        '<13I2Q', 43, 1, w, h, 0, 0, 1, count, 0, 80 + 24 * count, len(dfd), 0, 0, 0, 0
    )
    output = bytearray(header + bytes(24 * count) + dfd)
    for i in reversed(range(count)):
        size = len(mips[i])
        struct.pack_into('<QQQ', output, 80 + 24 * i, len(output), size, size)
        output.extend(mips[i])
    path.write_bytes(output)


def leaf_cluster(mesh, origin, yaw, pitch, roll, size, tile, close):
    """Anchor the stem to a fork and arc nearby foliage under its own weight."""
    along = np.array([cos(yaw) * cos(pitch), sin(pitch), sin(yaw) * cos(pitch)])
    across = np.array([-sin(yaw), 0, cos(yaw)])
    lateral = across * cos(roll) + np.cross(along, across) * sin(roll)
    left, right = (tile + 0.002) / TILES, (tile + 0.998) / TILES
    width = lateral * size * 0.5
    peak = origin + along * size
    rows = [[origin - width, origin + width]]
    coords = [[(left, 0.998), (right, 0.998)]]
    if close:
        center = origin + (0.5 * along + np.array([0, 0.116, 0])) * size
        rows.append([center - width, center + width])
        coords.append([(left, 0.5), (right, 0.5)])
        width = width * 0.95 + np.cross(along, width) * (0.29 if tile % 2 else -0.29)
    rows.append([peak - width, peak + width])
    coords.append([(left, 0.002), (right, 0.002)])
    mesh.strip(rows, coords)


def crown(bark, foliage, rng, spine, angle, radius, close):
    # Stagger branch collars along the trunk. Give growth its own stream so
    # adding forks doesn't move the forest, understory or stones.
    growth = random.Random(angle)
    count = 17 if close else 10
    up = np.array([0.0, 1.0, 0.0])
    for i in range(count):
        f = i / count
        a = angle + i * 2.39996 + rng.uniform(-0.21, 0.21)
        level = 1.85 + 6.92 * f + growth.uniform(-0.13, 0.13)
        root = spine[int(level)] + (level % 1) * (spine[int(level) + 1] - spine[int(level)])
        axis = np.array([cos(a), 0, sin(a)])
        side = np.array([-sin(a), 0, cos(a)])
        reach = (1.0 - 0.65 * f) * rng.uniform(2.45, 4.5) * (0.83 + 0.25 * sin(f * 4.1))
        lift = rng.uniform(0.48, 1.25)
        rise = rng.uniform(1.15, 2.35) + 0.33 * f
        bow = growth.uniform(-0.4, 0.4)
        foot = root + axis * reach * 0.22 + side * bow * 0.27 + up * lift * 0.54
        joint = root + axis * reach * 0.46 + side * bow + up * lift * 0.79
        elbow = root + axis * reach * 0.74 + side * bow * 0.72 + up * (lift * 0.64 + rise * 0.23)
        tip = root + axis * reach + side * growth.uniform(-0.35, 0.35) + up * rise
        thickness = radius * (0.48 - 0.31 * f) * growth.uniform(0.82, 1.15)
        if close:
            bark.tube(
                [root, foot, joint, elbow, tip],
                [thickness, thickness * 0.78, thickness * 0.61, thickness * 0.35, 0.014],
                5,
            )
        else:
            bark.tube([root, joint, tip], [thickness, thickness * 0.61, 0.014], 3)
        # Distribute laterals from the inner limb to the crown perimeter.
        attachments = [foot, joint, elbow, tip] if close else [joint, tip]
        for k, base in enumerate(attachments):
            q = k / 3 if close else float(k)
            delta = rng.uniform(-0.46, 0.74)
            divergence = (1 if (i + k) % 2 else -1) * growth.uniform(0.58, 1.33)
            heading = a + divergence * (1.0 - 0.55 * q)
            out = np.array([cos(heading), 0, sin(heading)])
            length = growth.uniform(1.04, 1.82) * (1.0 - 0.35 * q) * (1.0 - 0.23 * f)
            rise2 = 0.19 + 0.53 * q + 0.29 * f + delta
            mid = (
                base
                + length * (0.41 * out + 0.12 * axis)
                + up * (rise2 * 0.43 + growth.uniform(-0.15, 0.14))
            )
            end = base + length * out + up * rise2
            rad = thickness * (0.44 - 0.23 * q)
            if close:
                bark.tube([base, mid, end], [rad, max(0.012, rad * 0.59), 0.006], 3)
            else:
                bark.tube([base, end], [rad, 0.008], 3)
                mid = (base + end) * 0.5

            add_shoots(bark, foliage, rng, base, mid, end, heading, f, i + k, close)


def add_shoots(bark, foliage, rng, base, mid, end, heading, height_fraction, variant, close):
    # Keep the established sequence of six variation samples and
    # one of three atlas variants per shoot for deterministic placement.
    count = 7 if close else 4
    for j in range(count):
        size = rng.uniform(0.84, 1.32) if close else rng.uniform(1.55, 2.08)
        fraction = (j + rng.uniform(0.32, 0.97)) / count
        spread = rng.uniform(0.53, 1.52) * (1 if j % 2 else -1)
        twig = rng.uniform(0.29, 0.70)
        roll = rng.uniform(-0.93, 0.93)
        pitch = rng.uniform(-0.47, 0.84) + 0.18 * height_fraction
        style = rng.randrange(3)
        yaw = heading + spread * (1.22 - 0.58 * fraction)
        if j == count - 1:
            origin = end
            yaw = heading
        elif fraction < 0.5:
            origin = base + (mid - base) * (2 * fraction)
        else:
            origin = mid + (end - mid) * (2 * fraction - 1)
        along = np.array([cos(yaw) * cos(pitch), sin(pitch), sin(yaw) * cos(pitch)])
        if close and j < 6 and j % 2 == 0:
            fork = origin + twig * along
            bark.tube([origin, fork], [0.012, 0.004], 3)
            origin = fork
        tile = (style + variant) % TILES
        leaf_cluster(foliage, origin, yaw, pitch, roll, size, tile, close)
        if close and j in (2, 6) and height_fraction < 0.6:
            # A second, drooping shoot on exposed lower forks.
            leaf_cluster(
                foliage,
                origin,
                yaw - spread * 0.85,
                -0.40 + pitch * 0.32,
                roll + 0.98,
                size * 0.73,
                (tile + 1) % TILES,
                True,
            )
