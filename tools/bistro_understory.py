"""Rooted, branching shrubs and understory for the Bistro walk.

The silhouette comes from geometry at every distance. Each leaf has a ridge
and a separate underside. UVs select colour and vein detail only.
"""

import random
from math import cos, sin, tau

import numpy as np
from PIL import Image

UP = np.array([0.0, 1.0, 0.0])
GOLDEN = 2.39996323
# Cool inner leaf, mature leaf, sunlit outer leaf, fresh tip, wood, stem,
# blossom colours and pollen. Each row in the texture holds one gradient.
COLORS = [
    (42, 66, 40),
    (58, 85, 43),
    (74, 99, 46),
    (85, 107, 52),
    (93, 116, 56),
    (110, 126, 61),
    (82, 60, 40),
    (76, 98, 43),
    (225, 211, 174),
    (145, 103, 165),
    (218, 153, 51),
    (236, 183, 55),
]
WOOD, STEM = 6, 7


def material(asset):
    y, x = np.mgrid[0:32, 0:64]
    x, y = (x + 0.5) / 64, (y + 0.5) / 32
    side = abs(x * 2 - 1)
    midrib = np.exp(-(side**2) * 180.0)
    vein = np.maximum(0, np.cos(39 * y + side * 3.6)) ** 8
    factor = 0.70 + 0.30 * (1 - y) + 0.10 * midrib + 0.035 * vein - 0.095 * side
    rgb = np.concatenate([factor[:, :, None] * c for c in COLORS])
    name = 'Understory.png'
    Image.fromarray(np.rint(np.clip(rgb, 0, 255)).astype('u1')).save(asset.destination / name)
    asset.doc['textures'].append({'source': len(asset.doc['images'])})
    asset.doc['images'].append({'uri': name, 'mimeType': 'image/png'})
    index = asset.material('Understory', (1.0, 1.0, 1.0), len(asset.doc['textures']) - 1, roughness=0.73)
    # The grove shaders use exact binary material tags. The material stays
    # opaque so there is no alpha-test or camera-dependent facing.
    asset.doc['materials'][index].update(alphaMode='OPAQUE', alphaCutoff=0.40625)
    return index


def radial(a):
    return np.array([cos(a), 0.0, sin(a)])


def unit(v):
    return v / max(np.linalg.norm(v), 1.0e-9)


def stem(mesh, points, radii, tone=WOOD):
    first = len(mesh.uv)
    mesh.tube(points, radii, 3)
    mesh.uv[first:] = [(0.2 + 0.6 * x, (tone + 0.65) / len(COLORS)) for x, _ in mesh.uv[first:]]


def leaf(mesh, base, vector, across, tone):
    # Two halves fold about the midrib. Split the underside at the boundary
    # for clean normals even with back-face culling in the opaque pass.
    arch = 0.29 * np.cross(vector, across) / np.linalg.norm(vector)
    mid = base + vector * 0.47
    left, right = mid + across, mid - across
    tip = base + vector
    start = len(mesh.vertices)
    mesh.vertices.extend((base, mid + arch, left, right, tip, base, left, right, tip))
    for u, v in (
        (0.5, 0.92),
        (0.5, 0.52),
        (0.03, 0.52),
        (0.97, 0.52),
        (0.5, 0.08),
        (0.5, 0.92),
        (0.03, 0.52),
        (0.97, 0.52),
        (0.5, 0.08),
    ):
        mesh.uv.append((u, (tone + v) / len(COLORS)))
    for i, j, k in ((0, 1, 2), (1, 4, 2), (0, 3, 1), (1, 3, 4), (5, 6, 7), (6, 8, 7)):
        mesh.tri.append((start + i, start + j, start + k))


def rounded_leaf(mesh, base, vector, across, tone, detail):
    # The boundary runs up one margin to the tip and down the other.
    # A raised midrib and a drooping tip break up head-on and edge-on views.
    arch = np.cross(vector, across) / np.linalg.norm(vector)
    profile = ((0.24, 0.67), (0.52, 1.0), (0.79, 0.64)) if detail == 2 else ((0.32, 0.93), (0.69, 0.78))
    edge = [(0.0, 0.0), *profile, (1.0, 0.0), *((s, -w) for s, w in reversed(profile))]
    points = [
        base + vector * s + across * w + arch * (0.23 * sin(s * tau * 0.5) - 0.14 * s * s + 0.09 * s * w)
        for s, w in edge
    ]
    uvs = [(0.5 + 0.46 * w, (tone + 0.93 - 0.86 * s) / len(COLORS)) for s, w in edge]
    n = len(edge)
    for side in (1, -1):
        center = len(mesh.vertices)
        mesh.vertices.append(base + vector * 0.49 + arch * (0.43 if side == 1 else 0.04))
        mesh.uv.append((0.5, (tone + 0.51) / len(COLORS)))
        mesh.vertices.extend(points)
        mesh.uv.extend(uvs)
        for i in range(n):
            a, b = center + 1 + i, center + 1 + (i + 1) % n
            mesh.tri.append((center, a, b) if side == 1 else (center, b, a))


def shoot(mesh, rng, base, tip, pairs, size, tint, detail):
    def blade(root, vector, across, tone):
        if detail:
            rounded_leaf(mesh, root, vector, across, tone, detail)
        else:
            leaf(mesh, root, vector, across, tone)

    axis = unit(tip - base)
    a = unit(np.cross(axis, UP))
    b = np.cross(axis, a)
    phase = rng.random() * tau
    for j in range(pairs):
        t = (j + rng.uniform(0.32, 0.8)) / pairs
        p = base + (tip - base) * t
        phi = phase + 1.55 * j
        arm = a * cos(phi) + b * sin(phi)
        for sign in (-1, 1):
            direction = unit(axis * (0.25 + 0.4 * t) + arm * sign + UP * rng.uniform(-0.12, 0.54))
            side = unit(np.cross(UP, direction))
            roll = rng.uniform(-0.74, 0.74)
            across = side * cos(roll) + np.cross(direction, side) * sin(roll)
            length = size * rng.uniform(0.8, 1.23) * (1.0 - 0.19 * t)
            tone = min(5, max(0, int(p[1] * 3.4 + t * 0.9 + tint + rng.uniform(-1.0, 0.92))))
            blade(p, direction * length, across * length * rng.uniform(0.24, 0.33), tone)
    blade(tip, axis * size * 0.71, unit(np.cross(UP, axis)) * size * 0.18, min(5, 3 + tint))


def shrub(mesh, layout, rng, index, detail):
    # Preserve the planting stream. Branch detail has a separate random
    # sequence, so changing leaf counts never repositions other vegetation.
    height = (1.04, 0.82, 1.16)[index]
    width = (0.76, 0.89, 0.65)[index]
    lean = radial(rng.random() * tau) * rng.uniform(0.05, 0.18)
    for j in range(28):
        reach, vigor, spread, bend = (layout.random() for _ in range(4))
        tint = layout.randrange(3) - 1
        if not detail and j % 4 == 3:
            continue
        angle = j * GOLDEN + (bend - 0.5) * 0.34
        out = radial(angle)
        across = radial(angle + tau / 4)
        r = width * (0.22 + 0.78 * ((j % 7 + reach) / 7) ** 0.65)
        h = height * (1.0 - 0.56 * (r / width) ** 2) * (0.83 + 0.35 * vigor)
        root = out * (0.11 + 0.19 * reach) - UP * 0.025
        knee = root * 0.68 + out * r * 0.45 + UP * h * 0.34
        fork = out * r * 0.82 + UP * h * 0.64 + lean * 0.52 + across * (spread - 0.5) * 0.17
        apex = out * r + UP * h + lean
        stem(mesh, [root, knee, fork, apex], [0.011, 0.008, 0.0045, 0.0018])
        size = (0.17, 0.128, 0.106)[detail]
        shoot(mesh, rng, fork, apex, (3, 4, 6)[detail], size, tint, detail)
        # Off-axis growth fills the lower flanks and breaks up the top line.
        origin = knee + (fork - knee) * rng.uniform(0.04, 0.77)
        offset = across * (1 if j % 2 else -1) * rng.uniform(0.14, 0.28)
        end = origin + offset + out * (0.11 + 0.15 * bend) + UP * h * (0.12 + 0.31 * spread)
        stem(mesh, [origin, end], [0.007, 0.002])
        shoot(mesh, rng, origin, end, (2, 3, 5)[detail], size, tint, detail)
        if detail and (detail == 2 or j % 2 == 0):
            # Short lower shoots turn away from the taller side branch.
            p = knee * 0.86 + root * 0.14
            q = p - offset * 0.74 + out * 0.175 + UP * rng.uniform(0.055, 0.22)
            stem(mesh, [p, q], [0.005, 0.0016])
            shoot(mesh, rng, p, q, 3, size * 0.91, tint - 1, detail)


def fern(mesh, layout, rng, index):
    # Curved rachis with opposed, tapering pinnae.
    for j in range(12):
        w, length, lift = layout.random(), layout.random(), layout.random()
        angle = j * GOLDEN + 0.17 * index
        out, side = radial(angle), radial(angle + tau / 4)
        size = 0.37 + 0.32 * length
        span = size * (1.0 - 0.56 * lift)

        path = [
            out * span * t * t + UP * size * t * (1.34 - 0.99 * t + 0.52 * lift)
            for t in (0.0, 0.38, 0.71, 1.0)
        ]
        stem(mesh, path, [0.0045, 0.0035, 0.002, 0.001], STEM)
        for k in range(6):
            t = (k + 0.5) / 6
            f = 0.55 + 2.45 * t
            p = path[int(f)] + (path[int(f) + 1] - path[int(f)]) * (f % 1)
            tangent = unit(path[int(f) + 1] - path[int(f)])
            length = size * (0.14 + 0.11 * w) * (1.0 - 0.79 * t * t)
            for sign in (-1, 1):
                v = unit(side * sign + tangent * (0.41 + 0.47 * t) + UP * rng.uniform(-0.14, 0.22))
                blade = unit(np.cross(np.cross(tangent, side), v))
                leaf(mesh, p, v * length, blade * length * 0.2, 2 + int(t * 3))


def flowers(mesh, layout, rng, index):
    for j in range(16):
        x, z, h, bend = (layout.random() for _ in range(4))
        color = layout.randrange(3)
        root = np.array([0.64 * x - 0.32, 0.0, 0.54 * z - 0.27])
        tip = root + UP * (0.18 + 0.28 * h) + radial(GOLDEN * j) * (0.02 + 0.088 * bend)
        stem(mesh, [root, tip], [0.003, 0.0016], STEM)
        for k in range(3):
            a = j * GOLDEN + k * 2.52
            leaf(
                mesh,
                root + (tip - root) * (0.18 + 0.17 * k),
                radial(a) * 0.072 + 0.042 * UP,
                radial(a + tau / 4) * 0.018,
                2 + k,
            )
        size = rng.uniform(0.016, 0.032)
        for k in range(5):
            a = j + tau * k / 5
            leaf(mesh, tip, (radial(a) + UP * 0.45) * size, radial(a + tau / 4) * size * 0.46, 8 + color)
        stem(mesh, [tip, tip + UP * size * 0.32], [size * 0.22, size * 0.14], 11)


def plant(kind, mesh, layout, index, detail):
    if kind == 'brush':
        shrub(mesh, layout, random.Random(7591 + index), index, detail)
        return
    grow = {'fern': fern, 'flower': flowers}[kind]
    grow(mesh, layout, random.Random(7591 + index), index)
