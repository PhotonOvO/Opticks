"""Build a deterministic woodland extension from an already baked BistroQuality.

Static geometry is glTF in metres. grass.bin stores the runtime growth field. Tree nodes share a small set of branch/crown
meshes. Camera samples and vegetation exclusions share the same spline.

All tree modes use the linden texture in resources/scene/GLTF_Bistro_ML.
--trees original keeps the original planting density. The dense default and
experimental octa mode share tree transforms. Reconfigure the cinematic
Apple Tile build after changing modes to match the packaged scene.
"""

import json
import random
import shutil
import tempfile
from math import cos, sin, tau
from pathlib import Path

import bistro_linden
import bistro_understory
import numpy as np
from android.bake_mobile_lighting import geometry
from bistro_tour import KEYS, PERIOD, tour, validate
from PIL import Image

SOURCE = Path('build/BistroQuality')
OUTPUT = Path('build/BistroForest')
DURATION = PERIOD + 120
# Camera keys with continuous view tangents at the two joins in the street.
TRAIL = [
    (42, 0.4, 1.85, -21, -64, 2),
    (46, -0.4, 1.9, -25, -115, 0),
    (50, -2.8, 1.86, -29, -110, -3),
    (56, -4.1, 1.78, -36, -91, -4),
    (65, -5.8, 2.45, -45, -112, 6),
    (73, -10.8, 2.33, -53, -129, 2),
    (81, -16.8, 1.83, -60, -146, -4),
    (87, -19.4, 1.63, -66, -133, -8),
    (94, -17.9, 1.92, -73, -105, -4),
    (102, -16.9, 2.2, -81, -132, 5),
    (110, -13, 3.45, -85, -191, -6),
    (118, -7.1, 4.1, -81, -237, -10),
    (127, -3.6, 3.3, -71, -259, -3),
    (136, -1.4, 2.3, -60, -277, 6),
    (145, -2.4, 2.56, -49, -259, 0),
    (154, -4.2, 2.1, -38, -276, -4),
    (161, -2.7, 1.93, -30.1, -308, 0),
    (165, 0.6, 2.15, -27.6, -352, 4),
]


def camera():
    keys = KEYS[:2] + TRAIL + [(t + 120, *pose) for t, *pose in KEYS if t >= 49]
    return tour(keys, DURATION)


def smooth(x):
    x = np.clip(x, 0, 1)
    return x * x * (3 - 2 * x)


def stream(z):
    return -21.35 + 1.95 * np.sin((z + 62) * 0.193) + 0.72 * np.sin(z * 0.39)


def height(x, z):
    # A flat apron underlaps the last paving stones by several centimetres.
    # Outside the walkable valley, the land rises toward forested ridges.
    rise = smooth((-z - 32) / 13)
    outer = smooth((np.hypot((x + 9) * 1.65, z + 65) - 30) / 64)
    h = (
        0.46
        + 0.14 * np.sin(x * 0.47 + z * 0.22)
        + 0.14 * np.sin(z * 0.35)
        + 0.1 * np.cos(x * 0.56 - z * 0.49)
    )
    h += outer * (9 + 4 * np.sin(0.081 * x + 0.12 * z) + 3 * np.cos(0.21 * z - 0.03 * x))
    bank = abs(x - stream(z))
    river = smooth((-z - 41) / 15)
    h = h * (1 - river) + river * (
        -0.74 + smooth((bank - 0.85) / 2.35) * (0.88 + h * smooth((bank - 2) / 4))
    )
    return 0.12 + rise * (h - 0.12)


def trail_distance(x, z, track):
    # Gather minimum XZ distance to densely sampled spline points.
    d = np.full(np.broadcast(x, z).shape, 1.0e6)
    for u, _, v, *_ in track[44 * 60 : 166 * 60 : 12]:
        np.minimum(d, (u - x) ** 2 + (v - z) ** 2, out=d)
    return np.sqrt(d)


def verify(docpath):
    *_, scene, _lights = geometry(docpath)
    poses = np.fromfile(docpath.parent / 'camera.bin', '<f4').reshape(-1, 5)
    validate(scene, poses, DURATION)


def unit(x):
    return x / np.maximum(np.linalg.norm(x, axis=-1, keepdims=True), 1.0e-9)


class Mesh:
    def __init__(self):
        self.vertices, self.uv, self.tri = [], [], []

    def strip(self, levels, coords):
        base = len(self.vertices)
        width = len(levels[0])
        for row, uv in zip(levels, coords, strict=True):
            self.vertices.extend(row)
            self.uv.extend(uv)
        for j in range(len(levels) - 1):
            for i in range(width - 1):
                k = base + j * width + i
                self.tri.extend(((k, k + width, k + 1), (k + 1, k + width, k + width + 1)))

    def tube(self, spine, radii, sides=6):
        spine = np.array(spine)
        rings, uv = [], []
        for k, (point, radius) in enumerate(zip(spine, radii, strict=True)):
            v = unit(spine[min(k + 1, len(spine) - 1)] - spine[max(0, k - 1)])
            a = unit(np.cross(v, [0.0, 0.0, 1.0] if abs(v[2]) < 0.95 else [1.0, 0.0, 0.0]))
            b = np.cross(a, v)
            rings.append(
                [
                    point + radius * (a * cos(tau * i / sides) + b * sin(tau * i / sides))
                    for i in range(sides + 1)
                ]
            )
            uv.append([(i / sides, k * 0.62) for i in range(sides + 1)])
        self.strip(rings, uv)

    def spray(self, p, azimuth, width, length, tilt, rect=(0, 0, 1, 1)):
        # Double-sided branch fan. Bottom edge is anchored to the twig.
        a, b, c, d = rect
        right = np.array([-sin(azimuth), 0, cos(azimuth)]) * width * 0.5
        tip = np.array([cos(azimuth) * cos(tilt), sin(tilt), sin(azimuth) * cos(tilt)]) * length
        self.strip(
            [[p - right, p + right], [p + tip - right, p + tip + right]],
            [[(a, d), (c, d)], [(a, b), (c, b)]],
        )


class Asset:
    def __init__(self, doc, destination):
        self.destination = destination
        self.doc, self.data = doc, bytearray()
        self.count = 0
        self.triangles = 0

    def material(self, name, colour, texture=None, cutoff=None, roughness=0.72):
        pbr = {'baseColorFactor': [*colour, 1], 'metallicFactor': 0, 'roughnessFactor': roughness}
        if texture is not None:
            pbr['baseColorTexture'] = {'index': texture}
        mat = {'name': name, 'pbrMetallicRoughness': pbr, 'doubleSided': True}
        if cutoff is not None:
            mat.update(alphaMode='MASK', alphaCutoff=cutoff)
        self.doc['materials'].append(mat)
        return len(self.doc['materials']) - 1

    def texture(self, material):
        src = self.doc['materials'][material]['extensions']['KHR_materials_pbrSpecularGlossiness']
        return src['diffuseTexture']['index']

    def accessor(self, values, kind):
        a = np.asarray(values, dtype='<u4' if kind == 'SCALAR' else '<f4')
        if not len(a) or not np.isfinite(a).all():
            raise ValueError(f'Invalid {kind} data')
        views = self.doc['bufferViews']
        views.append(
            {'buffer': len(self.doc['buffers']), 'byteOffset': len(self.data), 'byteLength': a.nbytes}
        )
        self.data.extend(a.tobytes())
        item = {
            'bufferView': len(views) - 1,
            'count': len(a),
            'type': kind,
            'componentType': 5125 if kind == 'SCALAR' else 5126,
        }
        if kind == 'VEC3':
            item.update(min=a.min(0).tolist(), max=a.max(0).tolist())
        self.doc['accessors'].append(item)
        return len(self.doc['accessors']) - 1

    def mesh(self, name, parts):
        primitives = []
        for material, m in parts:
            if not len(m.tri):
                continue
            v = np.asarray(m.vertices, dtype=float)
            tri = np.asarray(m.tri)
            if tri.min() < 0 or tri.max() >= len(v):
                raise ValueError(f'Invalid triangle in {name}')
            a, b, c = v[tri].transpose(1, 0, 2)
            n = np.cross(b - a, c - a)
            normals = np.zeros_like(v)
            for ids in tri.T:
                np.add.at(normals, ids, n)
            normals = unit(normals)
            normals[np.linalg.norm(normals, axis=1) < 0.5] = (0, 1, 0)
            attrs = {
                'POSITION': self.accessor(v, 'VEC3'),
                'NORMAL': self.accessor(normals, 'VEC3'),
                'TEXCOORD_0': self.accessor(m.uv, 'VEC2'),
            }
            primitives.append(
                {'attributes': attrs, 'indices': self.accessor(tri.ravel(), 'SCALAR'), 'material': material}
            )
        self.doc['meshes'].append({'name': name, 'primitives': primitives})
        return len(self.doc['meshes']) - 1

    def place(self, mesh, pos=(0, 0, 0), scale=1.0, angle=0.0):
        node = {
            'name': self.doc['meshes'][mesh]['name'],
            'mesh': mesh,
            'translation': list(pos),
            'scale': [scale] * 3,
            'rotation': [0, sin(angle / 2), 0, cos(angle / 2)],
        }
        self.doc['scenes'][self.doc.get('scene', 0)]['nodes'].append(len(self.doc['nodes']))
        self.doc['nodes'].append(node)
        self.count += 1
        for p in self.doc['meshes'][mesh]['primitives']:
            self.triangles += self.doc['accessors'][p['indices']]['count'] // 3

    def replace_model(self, node, model):
        for mesh, sign in ((node['mesh'], -1), (model, 1)):
            for p in self.doc['meshes'][mesh]['primitives']:
                self.triangles += sign * (self.doc['accessors'][p['indices']]['count'] // 3)
        node['mesh'] = model

    def write(self):
        self.doc['buffers'].append({'uri': 'grove.bin', 'byteLength': len(self.data)})
        (self.destination / 'grove.bin').write_bytes(self.data)
        (self.destination / 'bistro.gltf').write_text(json.dumps(self.doc, allow_nan=False))
        print(
            f'Grove: {self.count} instances, {self.triangles:,} triangles, {len(self.data) / 2**20:.1f} MiB'
        )


def landscape(asset, track, seed):
    # Concentrate texture samples and tessellation along the walkable corridor.
    # Clamp beyond its boundary, where terrain is screened by the outer trees.
    rng = np.random.default_rng(seed)
    size = 1536
    z, x = np.mgrid[0:size, 0:size].astype('f')
    z = z * (92 / size) - 116
    x = x * (92 / size) - 56
    field = np.zeros(x.shape, 'f')
    for freq, amplitude in [(16, 1.0), (48, 0.62), (112, 0.47), (320, 0.43), (819, 0.34), (size, 0.31)]:
        layer = Image.fromarray(rng.normal(size=(freq, freq)).astype('f'))
        field += np.asarray(layer.resize((size, size), Image.Resampling.BICUBIC)) * amplitude
    dist = trail_distance(x[::4, ::4], z[::4, ::4], track)
    path = np.asarray(Image.fromarray(dist.astype('f')).resize((size, size), Image.Resampling.BILINEAR))
    bare = 1 - smooth((path - 0.40 + field * 0.21) / 0.72)
    edge = 1 - smooth((abs(x - stream(z)) - 2 + field * 0.13) / 1.65)
    soil = np.maximum(bare, edge)
    base = np.array([58, 69, 33], 'f') + soil[..., None] * [47, 16, 26]
    brightness = np.clip(0.85 + field * 0.168 - 0.24 * edge, 0.37, 1.47)
    Image.fromarray(np.uint8(base * brightness[..., None])).save(asset.destination / 'woodland.png')
    asset.doc['textures'].append({'source': len(asset.doc['images'])})
    asset.doc['images'].append({'uri': 'woodland.png', 'mimeType': 'image/png'})
    ground = asset.material('GroveSoil', (1.0, 1.0, 1.0), len(asset.doc['textures']) - 1)

    xs = np.r_[np.arange(-110, -38, 2), np.arange(-38, 15, 0.4), np.arange(15, 90, 2), 90.0]
    zs = np.r_[np.arange(-226, -102, 2), np.arange(-102, -26, 0.4), -26.0]
    x, z = np.meshgrid(xs, zs)
    h = height(x, z)
    # Hide the southern edge beneath the visible stone sill, away from the street.
    h -= 2 * smooth((z + 43) / 12) * smooth((x - 1) / 2)
    h -= 1.5 * smooth((z + 35) / 7) * smooth((-x - 5) / 2)
    surface = Mesh()
    surface.vertices = np.stack([x, h, z], -1).reshape(-1, 3)
    surface.uv = np.clip(np.stack([(x + 56) / 92, (z + 116) / 92], -1).reshape(-1, 2), 0.002, 0.998)
    n = len(xs)
    k = np.arange(x.size).reshape(x.shape)[:-1, :-1].ravel()
    surface.tri = np.concatenate([np.stack([k, k + n, k + 1], 1), np.stack([k + 1, k + n, k + n + 1], 1)])
    asset.place(asset.mesh('Valley', [(ground, surface)]))
    grass_field(asset.destination / 'grass.bin', xs, zs, h, track, seed)

    water = Mesh()
    river_z = np.arange(-226, -42, 0.5)
    river_x = stream(river_z)
    # Upward winding, paired banks cut out by the terrain depth test.
    water.strip(
        [[(u - 3.6, 0.035, v), (u + 3.6, 0.035, v)] for u, v in zip(river_x, river_z)],
        [[(0, v), (1, v)] for v in river_z],
    )
    asset.place(
        asset.mesh('Stream', [(asset.material('GroveWater', (0.018, 0.043, 0.032), roughness=0.12), water)])
    )


# UV rectangles isolate individual fans on the Bistro boxwood atlas.
CLUMPS = [
    (0.0, 0.006, 0.242, 0.239),
    (0.25, 0.008, 0.483, 0.242),
    (0.004, 0.26, 0.248, 0.492),
    (0.02, 0.544, 0.478, 0.731),
    (0.524, 0.555, 0.97, 0.747),
]


def tree(asset, rng, materials, number, close, prototypes):
    bark, foliage = Mesh(), Mesh()
    angle = rng.random() * tau
    height_m = rng.uniform(9.5, 15.5)
    lean = np.array([cos(angle), 0, sin(angle)]) * rng.uniform(0.25, 1.65)
    spine = [
        lean * t * t + np.array([0.12 * sin(t * 7), t * height_m, 0.13 * sin(9 * t)])
        for t in np.linspace(0, 1, 10)
    ]
    radius = rng.uniform(0.19, 0.37)
    bark.tube(
        spine,
        [radius * v for v in (1.65, 1.0, 0.91, 0.76, 0.66, 0.54, 0.42, 0.35, 0.17, 0.02)],
        9 if close else 5,
    )
    if close:
        for i in range(5):
            a = i * tau / 5 + angle
            bark.tube(
                [spine[0] + [cos(a) * 1.1, 0.02, sin(a) * 1.1], spine[0] + [0, 0.42, 0], spine[1]],
                [0.045, 0.19, 0.03],
                5,
            )
    bistro_linden.crown(bark, foliage, rng, spine, angle, radius, close)
    parts = [(materials['bark'], bark), (materials['leaves'][number % 3], foliage)]
    model = asset.mesh(f'Linden{number}', parts)
    if not close:
        prototypes[model] = parts
    return model


def boulder(rng):
    m = Mesh()
    rings, uv = [], []
    for i, (y, r) in enumerate([(-0.42, 0.77), (0.08, 1), (0.52, 0.73), (0.68, 0.005)]):
        row = []
        for j in range(8):
            a = tau * j / 8
            f = r * rng.uniform(0.79, 1.22)
            row.append((sin(a) * f + 0.11 * i, y + rng.uniform(-0.075, 0.075), -0.73 * cos(a) * f))
        rings.append(row + [row[0]])
        uv.append([(k / 8, i * 0.3) for k in range(9)])
    m.strip(rings, uv)
    return m


def plant_pack(asset, rng, materials, kind, index, detail=0):
    m = Mesh()
    bistro_understory.plant(kind, m, rng, index, detail)
    name = f'{kind}{index}' + (f'-detail{detail}' if detail else '')
    return asset.mesh(name, [(materials['understory'], m)])


def refine_shrubs(asset, track, materials, start_state, brushes):
    # Fixed per plant across the whole tour. An approaching camera never
    # swaps topology or changes the silhouette of a visible plant.
    variants = {}
    for detail in (1, 2):
        rng = random.Random()
        rng.setstate(start_state)
        for index, base in enumerate(brushes):
            variants[base, detail] = plant_pack(asset, rng, materials, 'brush', index, detail)
    x, z = track[:, [0, 2]].T
    counts = [0, 0, 0]
    for node in asset.doc['nodes']:
        base = node.get('mesh')
        if base not in brushes:
            continue
        u, _, v = node['translation']
        distance = np.sqrt(((x - u) ** 2 + (z - v) ** 2).min()) / node['scale'][0]
        detail = 2 if distance < 3.3 else 1 if distance < 5.3 else 0
        counts[detail] += 1
        if detail:
            asset.replace_model(node, variants[base, detail])
    print('Shrubs by detail', counts)


def vegetation(asset, track, seed, trees):
    rng = random.Random(seed)
    field = np.random.default_rng(seed + 23)
    atlas = 'LindenSprays.ktx2'
    leaves = bistro_linden.bake(asset.destination / atlas)
    asset.doc['textures'].append({'source': len(asset.doc['images'])})
    asset.doc['images'].append({'uri': atlas, 'mimeType': 'image/ktx2'})
    leaf_texture = len(asset.doc['textures']) - 1
    materials = {
        'bark': asset.material('GroveBark', (0.56, 0.49, 0.43), asset.texture(105), roughness=0.61),
        'rock': asset.material('GroveRock', (0.52, 0.55, 0.51), asset.texture(211), roughness=0.56),
        'leaves': [
            asset.material('GroveLeaf' + str(i), tint, leaf_texture, 0.453125)
            for i, tint in enumerate([(0.64, 0.55, 0.72), (0.54, 0.52, 0.74), (0.76, 0.62, 0.64)])
        ],
        'ivy': asset.material('GroveIvy', (0.73, 0.97, 0.57), asset.texture(207), 0.421875),
        'understory': bistro_understory.material(asset),
    }
    prototypes = {}
    models = [tree(asset, rng, materials, i, i < 5, prototypes) for i in range(9)]
    rocks = [asset.mesh(f'Schist{i}', [(materials['rock'], boulder(rng))]) for i in range(4)]
    shrub_state = rng.getstate()
    herbs = {
        kind: [plant_pack(asset, rng, materials, kind, i) for i in range(3)]
        for kind in ('brush', 'fern', 'flower')
    }

    # Densify in the visitor corridor. The distant belt uses simpler fixed
    # meshes, so a camera change cannot cause a discrete LOD switch.
    placed = []

    def place(kind, x, z, scale, offset):
        asset.place(rng.choice(kind), (x, float(height(x, z)) + offset, z), scale, rng.random() * tau)

    for n, x0, x1, z0, z1, spacing in [(640, -38, 13, -106, -29, 3.65), (1550, -108, 88, -222, -45, 6.2)]:
        x, z = field.uniform(x0, x1, n), field.uniform(z0, z1, n)
        distance = trail_distance(x, z, track)
        bank = abs(x - stream(z))
        for i in range(n):
            u, v = x[i], z[i]
            if v > -44 and not (-8 < u < -1.5 and v < -30):
                continue
            corridor = 6.15 if v < -68 else 3.3
            if distance[i] < corridor or bank[i] < 3.45:
                continue
            if -18 < u < 2 and -73 < v < -49 and rng.random() < 0.77:
                continue
            if any((u - a) ** 2 + (v - b) ** 2 < spacing**2 for a, b in placed):
                continue
            placed.append((u, v))
            near = distance[i] < 15
            place(models[:5] if near else models[5:], u, v, rng.uniform(0.73, 1.23), -0.23)
    belt = len(placed)
    n = 2500
    x, z = field.uniform(-36, 10, n), field.uniform(-99, -29, n)
    d = trail_distance(x, z, track)
    bank = abs(x - stream(z))
    for i in range(n):
        u, v = x[i], z[i]
        if v > -44 and not (-7.8 < u < -0.95 and v < -29):
            continue
        if d[i] < 1.25 or d[i] > 16:
            continue
        if bank[i] < 3.25 and v < -48:
            if rng.random() < 0.66:
                place(rocks, u, v, rng.uniform(0.21, 1.19), -0.095)
        elif rng.random() < 0.13:
            place(rocks, u, v, rng.uniform(0.17, 0.81), -0.07)
        elif d[i] > 2.85 and rng.random() < 0.3:
            place(herbs['brush'], u, v, rng.uniform(0.49, 1.56), -0.074)
        elif d[i] < 6 or bank[i] < 4:
            kind = 'fern' if rng.random() < 0.69 else 'flower'
            place(herbs[kind], u, v, rng.uniform(0.64, 1.37), -0.025)
    # Screen the scenery backs along the two sides of the old map. Keep
    # the centre of the opening clear when looking back toward the street.
    for i, (u, v) in enumerate(
        [
            (1, -45),
            (4, -46.5),
            (7, -46),
            (10, -47),
            (14, -46),
            (-9, -37),
            (-12, -39),
            (-14, -36),
            (-17, -39),
            (-19, -41),
            (-12, -44),
            (-16, -46),
            (-10, -46),
            (-13, -50),
        ]
    ):
        if any((u - a) ** 2 + (v - b) ** 2 < 2.25 for a, b in placed):
            continue
        place(models[:5], u, v, (1.12, 0.81, 1.26, 0.65)[i % 4], -0.18)
        belt += 1
        for j in range(5):
            place(herbs['brush'], u + cos(j) * 1.8, v + sin(j) * 1.7, rng.uniform(0.77, 1.63), -0.075)
    if trees != 'original':
        # Keep the original distribution, brush, wind phases and camera identical.
        extra = np.random.default_rng(seed + 107)
        x, z = extra.uniform(-94, 69, 3600), extra.uniform(-171, -45, 3600)
        distances = trail_distance(x, z, track)
        for u, v, d in zip(x, z, distances, strict=True):
            if d < 31 or abs(u - stream(v)) < 3.45:
                continue
            if any((u - a) ** 2 + (v - b) ** 2 < 4.55**2 for a, b in placed):
                continue
            placed.append((u, v))
            asset.place(
                int(extra.choice(models[5:])),
                (u, height(u, v) - 0.23, v),
                extra.uniform(0.73, 1.23),
                extra.uniform(0, tau),
            )
            belt += 1
    if trees == 'octa':
        import bistro_impostors as octa

        maps = octa.textures(leaves)
        proxies = {
            m: octa.bake(asset, Mesh(), parts, maps, k) for k, (m, parts) in enumerate(prototypes.items())
        }
        # Assign once for the full loop, including the city. Never swap LOD in motion.
        path = track[:, [0, 2]].T
        count = 0
        for node in asset.doc['nodes']:
            m = node.get('mesh')
            if m not in proxies:
                continue
            u, _, v = node['translation']
            if ((path[0] - u) ** 2 + (path[1] - v) ** 2).min() < 30**2:
                continue
            asset.replace_model(node, proxies[m])
            count += 1
        print(count, 'fixed distant impostors')
    print(belt, 'trees')
    entrance(asset, materials, herbs, rng)
    floor_detail(asset, track, materials, field)
    refine_shrubs(asset, track, materials, shrub_state, herbs['brush'])


def grass_field(path, xs, zs, terrain, track, seed):
    # A 20 cm lattice subdivides the valley triangles. Interpolate across the
    # same diagonal as the mesh so roots stay on the rendered bank and slopes.
    x = np.linspace(-110, 90, 1001)[None, :]
    z = np.linspace(-226, -26, 1001)[:, None]
    i = np.clip(np.searchsorted(xs, x) - 1, 0, len(xs) - 2)
    j = np.clip(np.searchsorted(zs, z) - 1, 0, len(zs) - 2)
    u = (x - xs[i]) / (xs[i + 1] - xs[i])
    v = (z - zs[j]) / (zs[j + 1] - zs[j])
    h = (
        terrain[j, i] * np.maximum(0, 1 - u - v)
        + terrain[j + 1, i + 1] * np.maximum(0, u + v - 1)
        + terrain[j, i + 1] * np.minimum(u, 1 - v)
        + terrain[j + 1, i] * np.minimum(1 - u, v)
    )
    rng = np.random.default_rng(seed + 79)
    coarse = rng.normal(size=(99, 99)).astype('f')
    patch = np.asarray(Image.fromarray(coarse).resize(h.shape, Image.Resampling.BICUBIC))
    grain = rng.uniform(-1, 1, h.shape)
    trail = np.full_like(h, 10.)
    corridor = np.s_[650:, 350:650]
    trail[corridor] = trail_distance(x[:, 350:650], z[650:], track)
    street = np.maximum(-44 - z, np.minimum(np.minimum(x + 7., -.75 - x), -28.8 - z))
    margin = np.minimum(np.minimum(street, (h - .058) * 3), trail - .74 + .075 * patch + .047 * grain)
    moisture = np.exp(-abs(abs(x - stream(z)) - 3.3) * .6)
    growth = np.clip(.19 + .047 * patch + .035 * grain + .115 * moisture, .09, .38)
    tint = np.clip(.44 - .25 * moisture + .16 * patch + .09 * grain, 0, 1)
    samples = np.stack([h, np.clip(margin, -1, 1), growth, tint], axis=-1).astype('<f2')
    # Each 1 m tile contains a duplicated border for independent GPU access.
    tiles = np.lib.stride_tricks.sliding_window_view(samples, (6, 6), axis=(0, 1))[::5, ::5]
    tiles = tiles.transpose(0, 1, 3, 4, 2)
    iz, ix = np.where(tiles[..., 1].max(axis=(2, 3)) > 0)
    active = tiles[iz, ix]
    data = np.empty(len(ix), dtype=[('bounds', '<f4', 4), ('field', '<f2', (6, 6, 4))])
    lo = active[..., 0].min(axis=(1, 2)).astype(float)
    hi = active[..., 0].max(axis=(1, 2)).astype(float)
    data['bounds'] = np.stack([ix - 110, (lo + hi) * .5, iz - 226, (hi - lo) * .5 + 1.6], axis=1)
    data['field'] = active
    assert data.itemsize == 304 and len(data) < 65536 and np.isfinite(active).all()
    with path.open('wb') as f:
        np.array([0x31525347, len(data), data.itemsize, 32], dtype='<u4').tofile(f)
        data.tofile(f)
    print(len(data), 'grass tiles, 32 x 32 roots per square metre before exclusions')


def entrance(asset, materials, herbs, rng):
    # The plain party walls facing the opening are two surveyed planes.
    # Follow the wall normals and stop vines short of the window corners.
    tendrils, ivy = Mesh(), Mesh()
    for x0, z0, slope, direction, length in [(0.91, -34, 0.216, -1, 7.98), (-6.38, -28, 1.087, 1, 4.0)]:

        def wall(z, y, gap, x0=x0, z0=z0, slope=slope, direction=direction):
            offset = 0.39 if direction > 0 and y > 3.1 else 0.0
            return np.array([x0 + slope * (z - z0) + direction * gap + offset, y, z])

        for i in range(18):
            root = z0 - length * rng.random()
            base = wall(root, 0.14, 0.27)
            asset.place(rng.choice(herbs['brush']), base, rng.uniform(0.48, 1.08), rng.random() * tau)
            climb = rng.uniform(1.6, 6.7)
            spine = []
            for h in np.arange(0.1, climb, 0.24):
                z = float(np.clip(root + 0.31 * sin(1.92 * h + i) + 0.12 * sin(4.5 * h), z0 - length, z0))
                tip = wall(z, h, 0.105)
                spine.append(tip)
                if rng.random() > 0.85:
                    continue
                for _ in range(2):
                    p = tip + [
                        direction * rng.uniform(0.035, 0.15),
                        rng.uniform(-0.17, 0.14),
                        rng.uniform(-0.16, 0.16),
                    ]
                    ivy.spray(
                        p,
                        rng.uniform(-0.5, 0.5) + (0.0 if direction > 0 else tau * 0.5),
                        rng.uniform(0.28, 0.65),
                        rng.uniform(0.27, 0.68),
                        rng.uniform(1.0, 1.6),
                        rng.choice(CLUMPS[:3]),
                    )
            tendrils.tube(spine, np.linspace(0.025, 0.004, len(spine)), 4)
    asset.place(asset.mesh('Climbing ivy', [(materials['bark'], tendrils), (materials['ivy'], ivy)]))


def floor_detail(asset, track, materials, field):
    # Broken runs of weathered stones, partly embedded in soil and water.
    bank = Mesh()
    for _ in range(330):
        z = field.uniform(-99, -53)
        x = stream(z) + field.choice([-1, 1]) * field.uniform(1.66, 2.58)
        radius = field.uniform(0.055, 0.54)
        b = boulder(field)
        start = len(bank.vertices)
        bank.vertices.extend(np.asarray(b.vertices) * radius + [x, float(height(x, z)) - 0.056, z])
        bank.tri.extend(np.asarray(b.tri) + start)
        bank.uv.extend(b.uv)
    asset.place(asset.mesh('Banks', [(materials['rock'], bank)]))

    # Storm-felled wood lies on the opposite bank, partly submerged.
    wood = Mesh()
    for z in [-61.0, -72.0, -81.0]:
        x = float(stream(z))
        wood.tube(
            [
                (x - 4.9, 0.65, z - 2.3),
                (x - 3.1, 0.33, z - 1),
                (x - 1.67, 0.14, z + 0.14),
                (x - 0.7, -0.09, z + 0.87),
            ],
            [0.24, 0.2, 0.16, 0.11],
            9,
        )
        wood.tube(
            [(x - 2.62, 0.28, z - 0.63), (x - 2.22, 0.58, z - 0.24), (x - 2.42, 0.91, z + 0.25)],
            [0.088, 0.059, 0.03],
            6,
        )
    asset.place(asset.mesh('Windfall', [(materials['bark'], wood)]))

    # Clustered individual curled leaves on the path. Use only isolated
    # opaque silhouettes from the existing leaf atlas.
    litter = Mesh()
    for _ in range(215):
        x, _, z, *_ = track[field.integers(48 * 60, 162 * 60)]
        x += field.uniform(-1.34, 1.34)
        z += field.uniform(-0.67, 0.67)
        for _ in range(field.integers(3, 19)):
            u, v = x + field.normal(0, 0.23), z + field.normal(0, 0.23)
            y = height(u, v)
            if y < 0.04:
                continue
            a = field.uniform(0, tau)
            r = field.uniform(0.068, 0.165)
            litter.spray(
                np.array([u, y + 0.022, v]),
                a,
                r,
                r * 0.87,
                field.uniform(-0.04, 0.19),
                (0.015, 0.015, 0.985, 0.985),
            )
    leaf = asset.material('Litter', (0.77, 0.59, 0.38), asset.texture(107), 0.49, roughness=0.49)
    asset.place(asset.mesh('Leaf litter', [(leaf, litter)]))


def build(seed, trees='dense'):
    if not (SOURCE / 'bistro.gltf').is_file():
        raise RuntimeError('Run tools/prepare_bistro_quality.py first')
    if seed < 0:
        raise ValueError('The seed must be nonnegative')
    # A different seed may put a branch in the camera path. Validate before
    # replacing any files in the Xcode asset directory.
    OUTPUT.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=OUTPUT.parent) as tmp:
        stage = Path(tmp)
        for p in SOURCE.iterdir():
            if p.is_file() and p.name not in ('camera.bin', 'bistro.gltf'):
                shutil.copy2(p, stage / p.name)
        asset = Asset(json.loads((SOURCE / 'bistro.gltf').read_bytes()), stage)
        track = camera()
        landscape(asset, track, seed)
        vegetation(asset, track, seed, trees)
        asset.write()
        track.tofile(stage / 'camera.bin')
        verify(stage / 'bistro.gltf')
        OUTPUT.mkdir(parents=True, exist_ok=True)
        for name in ('tuft.png', 'blade.png', 'LindenSprays.png'):
            (OUTPUT / name).unlink(missing_ok=True)
        if trees != 'octa':
            for stale in OUTPUT.glob('GroveOcta[0-3]*.png'):
                stale.unlink()
        for source in stage.iterdir():
            source.replace(OUTPUT / source.name)


if __name__ == '__main__':
    import argparse

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--seed', type=int, default=1729)
    parser.add_argument('--trees', choices=['original', 'dense', 'octa'], default='dense')
    args = parser.parse_args()
    build(args.seed, args.trees)
