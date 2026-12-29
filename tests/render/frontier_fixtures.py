"""Deterministic, self-contained Frontier test scenes and continuous shot lists.

Usage: python3 tests/render/frontier_fixtures.py <empty-or-generated directory>
The frame file contains column-major camera transforms, not view matrices.
"""
import argparse
import json
import math
from pathlib import Path

import numpy as np
from PIL import Image


def save(path, value):
    path.write_text(json.dumps(value, indent=2, allow_nan=False) + "\n", encoding="utf8")


def camera(position, target=(0, 0, 0)):
    z = np.subtract(position, target, dtype=float)
    z /= np.linalg.norm(z)
    x = np.cross([0, 1, 0], z)
    x /= np.linalg.norm(x)
    m = np.eye(4)
    m[:3] = np.array([x, np.cross(z, x), z, position]).T
    return m.T.flatten().tolist()


def box(inward=False):
    vertices, indices = [], []
    for axis in range(3):
        for side in (-1, 1):
            n = np.eye(3)[axis] * side
            u = np.eye(3)[(axis + 1) % 3]
            v = np.cross(n, u)
            first = len(vertices)
            for s, t in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
                vertices.append([*((n+s*u+t*v)*.5), *(-n if inward else n), (s+1)/2, (1-t)/2])
            tri = [0, 1, 2, 0, 2, 3]
            indices.extend(first + i for i in (tri[::-1] if inward else tri))
    return vertices, indices


def sphere(rings=18, sides=32):
    vertices, indices = [], []
    for j in range(rings + 1):
        lat = math.pi*(j/rings-.5)
        for i in range(sides + 1):
            a = 2*math.pi*i/sides
            n = [math.sin(a)*math.cos(lat), math.sin(lat), math.cos(a)*math.cos(lat)]
            vertices.append([*n, *n, i/sides, 1-j/rings])
            if j == rings or i == sides:
                continue
            k = j*(sides+1)+i
            if j:
                indices.extend((k, k+1, k+sides+1))
            if j+1 < rings:
                indices.extend((k+1, k+sides+2, k+sides+1))
    return vertices, indices


class Scene:
    def __init__(self, root, name):
        self.root, self.name = root, name
        self.data = bytearray()
        self.meshes = {}
        self.geometry = {}
        self.doc = dict(asset={"version": "2.0"}, scene=0, scenes=[{"nodes": []}],
                        nodes=[], meshes=[], materials=[], bufferViews=[], accessors=[],
                        cameras=[dict(type="perspective", perspective=dict(
                            yfov=math.radians(45), znear=.05, zfar=100))])
        self.node(name="camera", camera=0, matrix=camera((0, 0, 6)))

    def node(self, **params):
        idx = len(self.doc["nodes"])
        self.doc["nodes"].append(params)
        self.doc["scenes"][0]["nodes"].append(idx)
        return idx

    def material(self, color=(.65, .65, .65), rough=.6, metal=0, emit=None, **params):
        pbr = dict(baseColorFactor=[*color, 1], metallicFactor=metal, roughnessFactor=rough)
        if emit is not None:
            params.update(emissiveFactor=list(emit))
        item = dict(pbrMetallicRoughness=pbr, **params)
        for ext in params.get("extensions", {}):
            if ext not in self.doc.setdefault("extensionsUsed", []):
                self.doc["extensionsUsed"].append(ext)
        self.doc["materials"].append(item)
        return len(self.doc["materials"])-1

    def accessor(self, array):
        idx = len(self.doc["accessors"])
        n = array.shape[1] if array.ndim > 1 else 1
        record = dict(bufferView=idx, count=len(array),
                      componentType=5126 if n > 1 else 5125,
                      type="VEC"+str(n) if n > 1 else "SCALAR")
        if n == 3:
            record.update(min=array.min(axis=0).tolist(), max=array.max(axis=0).tolist())
        self.doc["bufferViews"].append(dict(buffer=0, byteOffset=len(self.data), byteLength=array.nbytes))
        self.data.extend(array.tobytes())
        self.doc["accessors"].append(record)
        return idx

    def add(self, material, position=(0, 0, 0), size=(1, 1, 1), kind="box", name=None):
        if kind not in self.geometry:
            verts, idx = sphere() if kind == "sphere" else box(kind == "inside")
            v = np.array(verts, dtype="<f4")
            attrs = dict(POSITION=self.accessor(v[:, :3]), NORMAL=self.accessor(v[:, 3:6]),
                         TEXCOORD_0=self.accessor(v[:, 6:]))
            self.geometry[kind] = dict(attributes=attrs, indices=self.accessor(np.array(idx, dtype="<u4")))
        key = (material, kind)
        if key not in self.meshes:
            self.meshes[key] = len(self.doc["meshes"])
            self.doc["meshes"].append(dict(primitives=[dict(**self.geometry[kind], material=material)]))
        return self.node(name=name or kind, mesh=self.meshes[key], translation=list(position), scale=list(size))

    def finish(self, expected, moving=None):
        binary = self.root / (self.name + ".bin")
        binary.write_bytes(self.data)
        self.doc["buffers"] = [dict(uri=binary.name, byteLength=len(self.data))]
        save(self.root / (self.name + ".gltf"), self.doc)
        shots = []
        for index in range(17):
            t = math.sin(2*math.pi*index/16) if index not in (0, 8, 16) else 0
            shot = dict(camera=camera((1.6*t, 0, 6)))
            if moving is not None:
                xyz = list(self.doc["nodes"][moving]["translation"])
                xyz[0] += 1.6*t
                shot.update(translations=[dict(node=moving, xyz=xyz)])
            shots.append(shot)
        save(self.root / (self.name + ".json"), shots)
        return dict(name=self.name, expectation=expected, frames=len(shots))


def generate(root):
    root.mkdir(parents=True, exist_ok=True)
    cases = []
    f = Scene(root, "furnace")
    f.add(f.material((0, 0, 0), emit=(1, 1, 1), doubleSided=True), size=(20, 20, 20), kind="inside")
    f.add(f.material((1, 1, 1), rough=.5), kind="sphere")
    cases.append(f.finish("Enclosing emitter has unit radiance. No external sun or sky."))

    f = Scene(root, "balls")
    for row in range(2):
        for col, rough in enumerate((.045, .25, .55, 1)):
            f.add(f.material((.8, .42, .18), rough, row), ((col-1.5)*1.7, row*1.8-.9, 0),
                  (.78,)*3, "sphere")
    cases.append(f.finish("Two rows of four balls. Metallic is 0/1, roughness increases to the right."))

    f = Scene(root, "wall")
    lights = "KHR_lights_punctual"
    f.doc.update(extensionsUsed=[lights], extensions={lights: dict(lights=[
        dict(type="directional", intensity=3.0, color=[1, .93, .86])])})
    f.node(name="sun", rotation=[0, math.sin(.21), 0, math.cos(.21)],
           extensions={lights: dict(light=0)})
    f.add(f.material((.7, .7, .7)), (0, 0, -1), (8, 5, .02))
    f.add(f.material((.1, .7, .2)), (-1.8, 0, -1.05), (2, 3, .02))
    moving = f.add(f.material((.85, .08, .08)), (0, 0, .7), (.65, 2.2, .4), name="occluder")
    cases.append(f.finish("Green panel behind wall is invisible. Red occluder returns to center.", moving))

    f = Scene(root, "mirror")
    for x, rough in [(-1.4, .045), (1.4, .55)]:
        f.add(f.material((.92,)*3, rough, 1), (x, 0, -.8), (2.75, 4, .08))
    moving = f.add(f.material((.7, .1, .05), emit=(1, .12, .02)), (0, 0, 1), (.5,)*3, "sphere")
    cases.append(f.finish("Reflected emitter is sharper on the left than on the right.", moving))

    f = Scene(root, "glass")
    f.add(f.material((1,)*3, .055, extensions={"KHR_materials_transmission": {"transmissionFactor": 1.0}}),
          (0, 0, 0), (3.6, 3, .04))
    f.add(f.material((0,)*3, emit=(.125, .625, 1)), (0, 0, -1), (6, 4, .05))
    cases.append(f.finish("Blue emitter remains visible through thin dielectric."))

    f = Scene(root, "window")
    wall = f.material((.68,)*3)
    f.add(wall, (0, 0, -2.5), (7, 5, .1))
    for y in (-2.5, 2.5):
        f.add(wall, (0, y, 2), (7, .1, 9))
    f.add(wall, (0, 0, 6.5), (7, 5, .1))
    f.add(wall, (3.5, 0, 2), (.1, 5, 9))
    for y in (-1.45, 1.45):
        f.add(wall, (-3.5, y, 2), (.1, 2.1, 9))
    for z, width in ((-1.0, 3), (4.0, 5)):
        f.add(wall, (-3.5, 0, z), (.1, .8, width))
    f.add(f.material((0,)*3, emit=(1, .9, .7)), (-3.8, 0, 1), (.1, 1.4, 1.5))
    f.add(f.material((.65, .16, .05)), (.6, -1.5, 0), kind="sphere")
    cases.append(f.finish("With external lights off, illumination enters only through the left aperture."))

    f = Scene(root, "instances")
    mat = f.material((.12, .46, .7), .3)
    for y in range(12):
        for x in range(24):
            f.add(mat, ((x-11.5)*.32, (y-5.5)*.32, .22*((x+y) % 3)), (.135,)*3, "sphere")
    cases.append(f.finish("288 instances share one sphere mesh. Gaps remain visible."))

    f = Scene(root, "checker")
    y, x = np.indices((1024, 1024))
    # Periods are coprime with the virtual tile size. Include both straight
    # edges and gradients, so a shifted gutter cannot pass on a flat color.
    rgb = np.stack((np.where((x//37+y//37) % 2, 240, 32), x//4, y//4), axis=2)
    Image.fromarray(rgb.astype("uint8")).save(root / "checker.png")
    f.doc.update(images=[dict(uri="checker.png")], textures=[dict(source=0)])
    mat = f.material((1,)*3)
    f.doc["materials"][mat]["pbrMetallicRoughness"]["baseColorTexture"] = dict(index=0)
    f.add(mat, size=(6, 4, .05))
    cases.append(f.finish("37 texel checkerboard and monotone gradients cross 64 texel page boundaries."))
    save(root / "cases.json", cases)
    return cases


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    generate(parser.parse_args().output)
