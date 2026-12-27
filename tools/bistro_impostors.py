"""Bake lower-hemisphere tree views for the ground-level Bistro tour.

Reference: Vladislav Kruteniuk, https://kvyverse.com/octahedral-tree-impostors
The input is our generated geometry and Bistro textures. The two textures
store sRGB/coverage and linear object-space normal/signed depth, respectively.
"""

import json
from pathlib import Path
from urllib.parse import unquote

import numpy as np
from embreex.mesh_construction import TriangleMesh
from embreex.rtcore_scene import EmbreeScene
from PIL import Image

GRID, SIZE, SS = 8, 160, 2
SOURCE = Path('resources/scene/GLTF_Bistro_ML')


def textures(leaves):
    doc = json.loads((SOURCE / 'bistro.gltf').read_bytes())
    spec = doc['materials'][105]['extensions']['KHR_materials_pbrSpecularGlossiness']
    source = doc['textures'][spec['diffuseTexture']['index']]['source']
    with Image.open(SOURCE / unquote(doc['images'][source]['uri'])) as image:
        return np.asarray(image.convert('RGBA')), leaves


def basis(i, j):
    x, z = (i - j) / 7, (i + j) / 7 - 1
    direction = np.array([x, abs(x) + abs(z) - 1, z])
    direction /= np.linalg.norm(direction)
    right = np.cross([0, 1, 0], direction)
    right /= np.linalg.norm(right)
    return right, np.cross(direction, right), direction


def capture(scene, uv, split, maps, tint, axes):
    right, up, eye = axes
    size = SIZE * SS
    t = (np.arange(size) + 0.5) * (2 / size) - 1
    origin = (2 * eye + t[None, :, None] * right - t[:, None, None] * up).reshape(-1, 3).astype('f')
    direction = -eye[None].astype('f')
    pixels = np.zeros((size * size, 8), 'f')
    active = np.arange(len(pixels))
    # Transparent hits must let the ray reach the branches behind them.
    while active.size:
        hit = scene.run(origin[active], direction, output=1)
        valid = hit['primID'] >= 0
        ids = active[valid]
        if not ids.size:
            break
        prim = hit['primID'][valid]
        a, b, c = uv[prim].transpose(1, 0, 2)
        st = (a + (b - a) * hit['u'][valid, None] + (c - a) * hit['v'][valid, None]) % 1
        rgba = np.empty((len(ids), 4), 'f')
        for k, tex in enumerate(maps):
            use = (prim >= split) == bool(k)
            x, y = (st[use] * tex.shape[1::-1]).astype(int).T
            rgba[use] = tex[y % tex.shape[0], x % tex.shape[1]] / 255.0
            rgba[use, :3] = rgba[use, :3] ** 2.2 * tint[k]
        keep = (prim < split) | (rgba[:, 3] >= 0.453125)
        point = origin[ids] + direction * hit['tfar'][valid, None]
        n = hit['Ng'][valid][keep]
        n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)
        n[n @ eye < 0] *= -1
        dst = ids[keep]
        pixels[dst, :3] = rgba[keep, :3]
        pixels[dst, 3] = 1
        pixels[dst, 4:7] = n * 0.5 + 0.5
        pixels[dst, 7] = (point[keep] @ eye) * 0.5 + 0.5
        active = ids[~keep]
        origin[active] = point[~keep] + direction * 0.00005
    out = pixels.reshape(SIZE, SS, SIZE, SS, 8).mean((1, 3))
    alpha = out[:, :, 3].copy()
    out /= np.maximum(alpha[:, :, None], 0.001)
    out[:, :, :3] **= 1 / 2.2
    # Extend the nearest valid texels within each tile before mip generation.
    filled = alpha > 0
    for _ in range(5):
        for axis, step in ((0, 1), (0, -1), (1, 1), (1, -1)):
            edge = ~filled & np.roll(filled, step, axis)
            y, x = np.where(edge)
            out[y, x] = out[(y - step * (axis == 0)) % SIZE, (x - step * (axis == 1)) % SIZE]
            filled |= edge
    out[~filled, 4:] = 0.5
    out[:, :, 3] = alpha
    return np.rint(np.clip(out, 0, 1) * 255).astype('u1')


def add_image(asset, name, pixels):
    Image.fromarray(pixels).save(asset.destination / name, compress_level=2)
    doc = asset.doc
    doc['images'].append({'uri': name})
    doc['textures'].append({'source': len(doc['images']) - 1})
    return {'index': len(doc['textures']) - 1}


def bake(asset, mesh, parts, maps, index):
    tri = np.concatenate([np.asarray(m.vertices)[m.tri] for _, m in parts])
    uv = np.concatenate([np.asarray(m.uv)[m.tri] for _, m in parts])
    tint = [
        asset.doc['materials'][mat]['pbrMetallicRoughness']['baseColorFactor'][:3] for mat, _ in parts
    ]
    # Center the sphere on the trunk. Encode radius in the proxy material.
    radius = tri[:, :, 1].max() * 0.51
    for _ in range(4):
        center = np.array([0.0, radius, 0.0])
        radius = max(radius, np.linalg.norm(tri - center, axis=2).max())
    center = np.array([0.0, radius, 0.0])
    if not 0 < radius <= 16:
        raise ValueError('Tree exceeds the radius range of the octa shader')
    scene = EmbreeScene()
    _geometry = TriangleMesh(scene, ((tri - center) / radius).astype('f'))
    atlas = np.empty((GRID * SIZE, GRID * SIZE, 8), 'u1')
    for j in range(GRID):
        for i in range(GRID):
            atlas[j * SIZE : (j + 1) * SIZE, i * SIZE : (i + 1) * SIZE] = capture(
                scene, uv, len(parts[0][1].tri), maps, tint, basis(i, j)
            )
    name = f'GroveOcta{index}'
    color = add_image(asset, name + '.png', atlas[:, :, :4])
    surface = add_image(asset, name + 'Surface.png', atlas[:, :, 4:])
    mat = asset.material(name, (1, 1, 1), color['index'], 0.390625, roughness=radius / 16)
    asset.doc['materials'][mat]['pbrMetallicRoughness']['metallicRoughnessTexture'] = surface
    # Union the silhouette over azimuth and the first two rings of elevation.
    # No vertex texture fetch or extra bindings in the Metal ICB. Adjacent
    # bands overlap in the bound computation, not in the rasterized geometry.
    views = atlas[:, :, 3].reshape(GRID, SIZE, GRID, SIZE).transpose(0, 2, 1, 3)
    rings = np.minimum(np.arange(GRID), np.arange(GRID)[::-1])
    union = views[np.minimum.outer(rings, rings) <= 1].max(0)
    for row in range(8):
        top, bottom = row / 8, (row + 1) / 8
        band = union[max(0, int(top * SIZE) - 10) : int(bottom * SIZE) + 10]
        cols = np.where(band.max(0) > 0)[0]
        left = max(0.0, cols.min() / SIZE - 0.10) if cols.size else 0.4
        right = min(1.0, (cols.max() + 1) / SIZE + 0.10) if cols.size else 0.6
        # Position.z == 0 and normal +Z identify the camera-facing strips.
        # The fixed shadow/RT silhouette uses a horizon view near +Z.
        mesh.strip(
            [
                [(radius * (2 * u - 1), 2 * radius * (1 - v), 0.0) for u in (left, right)]
                for v in (top, bottom)
            ],
            [[((7 + u) / GRID, (7 + v) / GRID) for u in (left, right)] for v in (top, bottom)],
        )
    # Static side and overhead silhouettes for shadow maps and secondary rays.
    for i, j in [(7, 0), (3, 3)]:
        x, y, _ = basis(i, j)
        mesh.strip(
            [[center + radius * (a * x + b * y) for a in (-1, 1)] for b in (1, -1)],
            [[((i + u) / GRID, (j + v) / GRID) for u in (0, 1)] for v in (0, 1)],
        )
    print(name, 'radius', round(radius, 2))
    return asset.mesh(name, [(mat, mesh)])
