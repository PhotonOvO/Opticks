"""Fit upright, round emissive meshes inside glass to the local depth atlas border."""
import numpy as np

from frontier_probes import DiffuseMaterials


SLICES = 16


def bulb_profile(scene, emitters, first, end, center, extent):
    # Sample the actual emissive texture around every ring. Starting inside the
    # housing avoids sampling the glass or an unrelated light behind it.
    angles = np.arange(32) * (2 * np.pi / 32)
    outward = np.stack([np.cos(angles), np.zeros_like(angles), np.sin(angles)], axis=1).astype("f")
    rays = np.tile(-outward, (SLICES, 1))
    radius = 1.6 * max(extent[0], extent[2])
    starts = center - radius * rays
    heights = ((np.arange(SLICES) + 0.5) / SLICES * 2 - 1) * extent[1]
    starts[:, 1] += np.repeat(heights, len(angles))
    depth, ids, bary = scene.trace(starts, rays, surface=True)
    valid = (ids >= first) & (ids < end) & (depth < radius)
    if not valid.any():
        raise ValueError("No emissive mesh found inside lamp")
    samples = np.zeros((len(rays), 4), dtype="f")
    samples[valid, 0] = radius - depth[valid]
    samples[valid, 1:] = emitters.albedo(ids[valid], bary[valid])
    return samples.reshape(SLICES, len(angles), 4).mean(axis=1)


def bake_lamps(scene, atlas, size, glass, bulb):
    if size < 8 + SLICES * 2 or glass == bulb:
        raise ValueError("Expected separate glass and bulb materials and a full tile border")
    shells, bulbs = [], []
    for mid, first, end in scene.primitive_ranges:
        material = scene.doc["materials"][mid]
        name = material.get("name")
        if name not in (glass, bulb):
            continue
        tri = scene.triangles[first:end]
        lo, hi = tri.min(axis=(0, 1)), tri.max(axis=(0, 1))
        if name == glass:
            transmission = material.get("extensions", {}).get("KHR_materials_transmission", {})
            if transmission.get("transmissionFactor", 0) <= 0:
                raise ValueError(f"{glass} has no transmission")
            shells.append((lo, hi))
        else:
            bulbs.append((lo, hi, first, end))
    points = np.array([p for light, p, _ in scene.lights if light["type"] == "point"])
    if not shells or not bulbs or not len(points):
        raise ValueError("Missing lamp glass, bulb or point light")
    emitters = DiffuseMaterials(scene, emission=True)
    used = set()
    for lo, hi, first, end in bulbs:
        center, extent = (lo + hi) / 2, (hi - lo) / 2
        boxes = [(a, b) for a, b in shells if np.all(a < lo) and np.all(b > hi)]
        if len(boxes) != 1 or extent.min() <= 0 or max(extent[0], extent[2]) > extent[1]:
            raise ValueError(f"Expected one upright bulb inside one glass housing at {center}")
        a, b = boxes[0]
        index = int(np.linalg.norm(points - center, axis=1).argmin())
        offset = center - points[index]
        if index in used or np.linalg.norm(offset) >= 0.5:
            raise ValueError(f"Missing unique nearby lamp light at {center}")
        profile = bulb_profile(scene, emitters, first, end, center, extent)
        if not profile[:, 1:].any():
            raise ValueError(f"Unlit emitter at {center}")
        used.add(index)
        y, x = divmod(index, 16)
        border = atlas[y * size, x * size:(x + 1) * size]
        border[3] = (1, SLICES, extent[1])
        border[4] = offset + 0.5
        border[5] = center - a
        border[6] = b - center
        border[7] = profile[:, 0].max()
        border[8:8 + SLICES * 2:2, 0] = profile[:, 0]
        border[9:9 + SLICES * 2:2] = profile[:, 1:]
    return len(used)
