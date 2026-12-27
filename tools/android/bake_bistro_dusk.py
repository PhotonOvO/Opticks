"""Bake a coarse, static sky-visibility and diffuse bounce field for Bistro ML."""
from pathlib import Path
import struct
import sys

import numpy as np
from embreex.mesh_construction import TriangleMesh
from embreex.rtcore_scene import EmbreeScene

from bake_mobile_lighting import scene_triangles, write_hdr


# Match the world-to-grid transform in mobileBistroLight and the key light in
# AndroidNativeApp. Each Y slice is a 128x128 XZ plane. Store 16 slices vertically.
SIDE = 128
LAYERS = 16
SUN = np.array([-.29, .72, .63], dtype="f")
SUN /= np.linalg.norm(SUN)


def albedo_mip(path):
    """Decode just one small ASTC mip. The staged ML scene uses 4x4 and 6x6."""
    from texture2ddecoder import decode_astc
    data = path.read_bytes()
    if data[:12] != b"\xabKTX 20\xbb\r\n\x1a\n":
        raise ValueError(f"Expected Bistro ML ASTC KTX2 image: {path}")
    fmt, _, width, height, _, _, _, levels, compression = struct.unpack_from("<9I", data, 12)
    block = {157: 4, 158: 4, 165: 6, 166: 6}.get(fmt)
    if not block or compression or min(width, height, levels) < 1 or max(width, height) > 2048:
        raise ValueError(f"Unsupported Bistro ML image: {path}")
    level = min(levels - 1, max(0, max(width, height).bit_length() - 7))
    w, h = max(1, width >> level), max(1, height >> level)
    offset, size, _ = struct.unpack_from("<3Q", data, 80 + 24*level)
    if size != ((w+block-1)//block) * ((h+block-1)//block) * 16 or offset + size > len(data):
        raise ValueError(f"Invalid ASTC mip: {path}")
    pixels = decode_astc(data[offset:offset+size], w, h, block, block)
    srgb = np.frombuffer(pixels, np.uint8).reshape(h, w, 4)[..., 2::-1].astype("f") / 255.
    return np.where(srgb <= .04045, srgb / 12.92, ((srgb+.055) / 1.055)**2.4)


def surface_colors(doc, external, uv, materials):
    # One representative sample per triangle keeps the ray loop independent
    # of the asset format. Light fixtures are evaluated by the live renderer.
    result = np.empty((len(materials), 3), dtype="f")
    for index in np.unique(materials):
        mat = doc["materials"][index]
        pbr = mat.get("extensions", {}).get("KHR_materials_pbrSpecularGlossiness",
                                            mat.get("pbrMetallicRoughness", {}))
        factor = pbr.get("diffuseFactor", pbr.get("baseColorFactor", [1]*4))
        tex = pbr.get("diffuseTexture", pbr.get("baseColorTexture"))
        ids = np.flatnonzero(materials == index)
        result[ids] = factor[:3]
        if tex:
            source = doc["textures"][tex["index"]]["source"]
            image = albedo_mip(external(doc["images"][source]["uri"]))
            h, w = image.shape[:2]
            u, v = (uv[ids].mean(axis=1) % 1).T
            result[ids] *= image[(v*h).astype(int) % h, (u*w).astype(int) % w]
    return np.clip(result, 0, .9)


def slice_origins(layer):
    z, x = np.mgrid[:SIDE, :SIDE]
    return np.stack([-46 + (x+.5)*.5, np.full_like(x, layer, dtype="f")+.25,
                     -28 + (z+.5)*.5], axis=-1).reshape(-1, 3).astype("f")


def integrate(scene, origins, colors):
    # Stratify the upper hemisphere. Use cosine weighting for the sky and
    # include low-angle wall hits for the scalar (direction-independent) bounce.
    samples = 48
    i = np.arange(samples, dtype="f") + .5
    y = i / samples
    r = np.sqrt(1 - y*y)
    dirs = np.stack([r*np.cos(2.399963*i), y, r*np.sin(2.399963*i)], axis=-1)
    ray = np.tile(dirs, (len(origins), 1))
    start = np.repeat(origins, samples, axis=0)
    hit = scene.run(start, ray, output=1)
    mask = hit["primID"] >= 0
    sky = ((~mask).reshape(-1, samples) * y).sum(axis=1) / y.sum()
    n = hit["Ng"][mask]
    n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1.e-8)
    n[(n*ray[mask]).sum(axis=1) > 0] *= -1
    position = start[mask] + ray[mask]*hit["tfar"][mask, None] + .025*n
    cosine = np.maximum((n*SUN).sum(axis=1), 0)
    lit = cosine > 0
    if lit.any():
        cosine[lit] *= scene.run(position[lit], np.tile(SUN, (lit.sum(), 1))) < 0
    bounce = np.zeros_like(ray)
    bounce[mask] = colors[hit["primID"][mask]] * (.45 + cosine[:, None] * [2.7, 1.84, 1.12])
    # The diffuse IBL still carries normal response and the sky's color.
    return (.30 + .76*sky[:, None] + bounce.reshape(-1, samples, 3).mean(axis=1))


def bake(path, output):
    doc, external, tri, uv, materials = scene_triangles(path, static_opaque=True)
    colors = surface_colors(doc, external, uv, materials)
    scene = EmbreeScene()
    mesh = TriangleMesh(scene, tri)  # Keep the backing geometry alive until the last query.
    layers = [integrate(scene, slice_origins(k), colors).reshape(SIDE, SIDE, 3) for k in range(LAYERS)]
    atlas = np.concatenate(layers, axis=0)
    if not np.isfinite(atlas).all():
        raise ValueError("Nonfinite sky or bounce sample")
    write_hdr(output, atlas)
    print(f"Bistro dusk: {len(tri)} static triangles, {len(layers)} layers, {atlas.min():.3f}..{atlas.max():.3f}")


if __name__ == "__main__":
    bake(Path(sys.argv[1]), Path(sys.argv[2]))
