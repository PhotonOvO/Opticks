"""Add up to four radiance probes to the lower half of the static lighting atlas."""
import numpy as np

from frontier_probes import DiffuseMaterials, integrate


def encode_box(box):
    center = np.asarray(box["anchor"], dtype="f")
    forward = np.asarray(box["forward"], dtype="f")
    extent = np.asarray(box["half_extent"], dtype="f")
    kind = {"window": 1, "reflection": 2}[box["kind"]]
    offset = float(box["inside"])
    if (center.shape != (3,) or extent.shape != (3,) or forward.shape != (2,)
            or not np.isfinite(np.r_[center, forward, extent, offset]).all()
            or np.linalg.norm(forward) < 1e-5 or np.min(extent) <= 0
            or (kind == 1 and offset <= extent[2]) or (kind == 2 and offset != 0)):
        raise ValueError("Invalid probe position, extent, forward direction or capture offset")
    forward = forward / np.linalg.norm(forward)
    capture = center + np.array([forward[0], 0, forward[1]], dtype="f") * offset
    return capture, np.array([np.maximum(center, 0), np.maximum(-center, 0),
                              [*(forward * 0.5 + 0.5), kind], extent, [offset, 0, 0]], dtype="f")


def append_captures(scene, volume, boxes, rays):
    if volume.shape != (1024, 1024, 3) or not 1 <= len(boxes) <= 4:
        raise ValueError("Expected a 1024-square volume and one to four probes")
    if rays.shape != (512 * 512, 3):
        raise ValueError("Expected four samples per 256-square octahedral texel")
    atlas = np.zeros((2048, 1024, 3), dtype="f")
    atlas[:1024] = volume
    materials = DiffuseMaterials(scene)
    emitters = DiffuseMaterials(scene, emission=True)
    rng = np.random.default_rng(4321)
    # Unused coefficients 54..58 in the first four 8x8 tiles store the boxes.
    atlas[7, 3] = [len(boxes), 1, 256]  # tile zero, offset 59
    for i, box in enumerate(boxes):
        origin, header = encode_box(box)
        for offset, value in enumerate(header, 54):
            atlas[offset // 8, 8 * i + offset % 8] = value
        print(f"Local probe {i + 1}/{len(boxes)} at {origin}", flush=True)
        origins = np.broadcast_to(origin, rays.shape)
        distance, sky, sun, local = integrate(scene, materials, origins, rays, rng, emitters=emitters)
        miss = distance >= 128
        # Direct misses use the live environment, bounced skylight uses its diffuse approximation.
        sky[miss] = 0
        guidance = np.stack((np.minimum(distance, 32), miss, np.zeros_like(distance)), axis=1)
        for column, signal in enumerate((sky, sun, local, guidance)):
            texels = signal.reshape(256, 2, 256, 2, 3).mean(axis=(1, 3))
            y, x = 1024 + i * 256, column * 256
            atlas[y:y+256, x:x+256] = texels
    return atlas
