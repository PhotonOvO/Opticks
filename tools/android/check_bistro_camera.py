"""Offline camera clearance check for the flat, rigid GLTF_Bistro scene."""
import json
from pathlib import Path

import numpy as np
from embreex.mesh_construction import TriangleMesh
from embreex.rtcore_scene import EmbreeScene

from bake_camera import bake


def geometry(root):
    model = json.loads((root / "bistro.gltf").read_bytes())
    payload = (root / "bistro.bin").read_bytes()

    def read(index, width):
        item = model["accessors"][index]
        view = model["bufferViews"][item["bufferView"]]
        dtype = np.dtype({5121: "u1", 5123: "<u2", 5125: "<u4", 5126: "<f4"}[item["componentType"]])
        if view["buffer"] or "sparse" in item or item["type"] != ("VEC3" if width == 3 else "SCALAR"):
            raise ValueError("Unsupported Bistro accessor")
        return np.ndarray((item["count"], width), dtype=dtype, buffer=payload,
                          offset=view.get("byteOffset", 0) + item.get("byteOffset", 0),
                          strides=(view.get("byteStride", width * dtype.itemsize), dtype.itemsize))

    vertices, triangles = [], []
    base = 0
    for index in model["scenes"][model.get("scene", 0)]["nodes"]:
        node = model["nodes"][index]
        if any(key in node for key in ("children", "scale", "matrix", "skin")):
            raise ValueError("Expected flat rigid Bistro nodes")
        if "mesh" not in node:
            continue
        q = np.array(node.get("rotation", [0, 0, 0, 1]))
        for primitive in model["meshes"][node["mesh"]]["primitives"]:
            if primitive.get("mode", 4) != 4:
                raise ValueError("Expected triangles")
            v = read(primitive["attributes"]["POSITION"], 3)
            rotated = v + 2 * np.cross(q[:3], np.cross(q[:3], v) + q[3] * v)
            vertices.append(rotated + node.get("translation", [0, 0, 0]))
            triangles.append(read(primitive["indices"], 1).astype(np.int32).reshape(-1, 3) + base)
            base += len(v)
    return np.concatenate(vertices).astype(np.float32), np.concatenate(triangles)


def check():
    source = Path(__file__).resolve()
    vertices, faces = geometry(source.parents[2] / "resources/GLTF_Bistro")
    scene = EmbreeScene()
    mesh = TriangleMesh(scene, vertices, faces)
    poses = np.array(list(bake(source.with_name("Bistro.camera"))), dtype=np.float32)
    eye = poses[:, :3].copy()

    def distance(direction):
        rays = np.broadcast_to(direction, eye.shape).astype(np.float32)
        return scene.run(eye, rays, output=1)["tfar"]

    delta = np.roll(eye, -1, axis=0) - eye
    step = np.linalg.norm(delta, axis=1)
    yaw, pitch = np.radians(poses[:, 3:]).T
    forward = np.column_stack((np.cos(yaw)*np.cos(pitch), np.sin(pitch), np.sin(yaw)*np.cos(pitch)))
    clearance = np.min([distance(axis) for axis in np.vstack((np.eye(3), -np.eye(3)))], axis=0)
    view = distance(forward)
    hit = distance(delta / step[:, None]) <= step
    print(f"{len(faces)} triangles, {len(poses)} segments, {hit.sum()} intersections, "
          f"axis clearance {clearance.min():.3f}, view {view.min():.3f}")
    invalid = np.flatnonzero(hit | (clearance < 0.35) | (view < 2))
    if invalid.size:
        raise ValueError(f"Inspect camera at {invalid[0] / 60:.3f} seconds")


if __name__ == "__main__":
    check()
