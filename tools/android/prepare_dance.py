"""Convert the supplied GeometryTF rig into a Bistro primitive and skin sidecar."""
import json
import shutil
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image


def append_actor(source, output, ml=False):
    path = output / "bistro.gltf"
    scene = json.loads(path.read_bytes())
    data = (source / "riggedMesh.bin").read_bytes()
    # This converter accepts only the shipped GeometryTF layout, not arbitrary .bin files.
    if (len(data) != 302178 or data[:10] != b"GeometryTF" or
            struct.unpack_from("<II", data, 214) != (19554, 5856) or
            struct.unpack_from("<I", data, 426)[0] != 65):
        raise ValueError("Unexpected GeometryTF layout")
    def array(offset, dtype, count, width):
        return np.frombuffer(data, dtype, count * width, offset).reshape(count, width)
    binds = array(482, "<f4", 65, 16)
    remap = array(4642, "<u4", 65, 1)
    indices = array(5230, "<u2", 19554, 1)
    position = array(44338, "<f4", 5856, 3)
    oct_xy = array(114610, "<u2", 5856, 2).astype("f") / 32767.5 - 1
    joints = array(138034, "<u2", 5856, 4)
    weights = array(184882, "<f4", 5856, 4)
    uv = array(278578, "<f2", 5856, 2).astype("<f4")
    if (indices.max() >= len(position) or joints.max() >= len(binds) or remap.max() >= 66
            or not all(np.isfinite(a).all() for a in (position, binds, weights, uv))
            or weights.min() < 0 or not np.allclose(weights.sum(axis=1), 1, atol=1e-5)):
        raise ValueError("Invalid skin data")
    z = 1 - np.abs(oct_xy).sum(axis=1, keepdims=True)
    xy = np.where(z < 0, (1 - np.abs(oct_xy[:, ::-1])) * np.where(oct_xy < 0, -1, 1), oct_xy)
    normal = np.column_stack((xy, z))
    normal /= np.linalg.norm(normal, axis=1, keepdims=True)
    blob = bytearray()

    def accessor(values, kind, component=5126):
        view = len(scene["bufferViews"])
        scene["bufferViews"].append(dict(buffer=len(scene["buffers"]), byteOffset=len(blob),
                                         byteLength=values.nbytes))
        blob.extend(values.tobytes())
        info = dict(bufferView=view, componentType=component, count=len(values), type=kind)
        if values is position:
            info.update(min=position.min(axis=0).tolist(), max=position.max(axis=0).tolist())
        scene["accessors"].append(info)
        return len(scene["accessors"]) - 1

    attrs = dict(POSITION=accessor(position, "VEC3"), NORMAL=accessor(normal.astype("<f4"), "VEC3"),
                 TEXCOORD_0=accessor(uv, "VEC2"))
    primitive = dict(attributes=attrs, indices=accessor(indices, "SCALAR", 5123),
                     material=len(scene["materials"]))
    scene["buffers"].append(dict(uri="actor.bin", byteLength=len(blob)))
    (output / "actor.bin").write_bytes(blob)
    texture = len(scene["textures"])
    scene["textures"].append(dict(source=len(scene["images"])))
    scene["images"].append(dict(uri="actor.png", mimeType="image/png"))
    with Image.open(source / "Stormtrooper_D.tex") as image:
        image.save(output / "actor.png")
    scene["materials"].append(dict(name="DanceSuit", pbrMetallicRoughness=dict(
        baseColorTexture=dict(index=texture), metallicFactor=0.1, roughnessFactor=0.55)))
    mesh = len(scene["meshes"])
    scene["meshes"].append(dict(name="DanceActor", primitives=[primitive]))
    scene["scenes"][scene.get("scene", 0)]["nodes"].append(len(scene["nodes"]))
    # Scene-root coordinates. ML has a raised plaza and a separate camera orbit.
    placement = [-21, 0.222, 8.5] if ml else [-13, -0.008, -0.55]
    facing = [0, -0.38268343, 0, 0.92387953] if ml else [0, -0.70710678, 0, 0.70710678]
    scene["nodes"].append(dict(name="DanceActor", mesh=mesh, translation=placement,
                               scale=[0.5]*3, rotation=facing))
    path.write_text(json.dumps(scene), encoding="utf-8")
    # A joint's box contains every point it can affect. The union of the
    # transformed boxes contains all convex linear-blend combinations.
    with (output / "actor.skin").open("wb") as out:
        out.write(struct.pack("<4sIII", b"SKN1", mesh, len(position), len(binds)))
        for i in range(len(binds)):
            points = position[((joints == i) & (weights > 0)).any(axis=1)]
            out.write(remap[i].tobytes() + binds[i].tobytes())
            if not len(points):
                points = np.zeros((1, 3), dtype="<f4")
            out.write(points.min(axis=0).tobytes() + points.max(axis=0).tobytes())
        # No normal map on this material. The 4-float tangent slot carries
        # integer joint + half weight. A negative fourth lane tags this format.
        packed = joints.astype("<f4") + weights * 0.5
        packed[:, 3] = -2 - packed[:, 3]
        out.write(packed.tobytes())
    for name in ("skeleton.ozz", "animations/dance.ozz", "License.txt"):
        shutil.copyfile(source / name, output / Path(name).name)


if __name__ == "__main__":
    append_actor(Path(sys.argv[1]), Path(sys.argv[2]), "--ml" in sys.argv[3:])
