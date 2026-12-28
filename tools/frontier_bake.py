"""Bake static Frontier lighting data from the external-buffer Bistro West glTF."""
import argparse
import json
from pathlib import Path
from urllib.parse import unquote

from embreex.mesh_construction import TriangleMesh
from embreex.rtcore_scene import EmbreeScene
import numpy as np
from PIL import Image

from android.bake_mobile_lighting import transform, write_hdr


def base_material(material):
    spec = material.get("extensions", {}).get("KHR_materials_pbrSpecularGlossiness")
    if spec is not None:
        return spec.get("diffuseFactor", [1] * 4), spec.get("diffuseTexture")
    pbr = material.get("pbrMetallicRoughness", {})
    return pbr.get("baseColorFactor", [1] * 4), pbr.get("baseColorTexture")


class StaticScene:
    """World-space triangles, perforated surfaces and lights in renderer traversal order."""

    def __init__(self, path, ray_bias=0.001):
        if not 0.00001 <= ray_bias <= 0.1:
            raise ValueError("Ray bias must match the supported rt_bias range")
        # Match the short end of visibility() in shader.frontier_hybrid.slang.
        self.light_endpoint = 2.0 * ray_bias + 0.0005
        self.root = path.resolve().parent
        self.doc = json.loads(path.read_bytes())
        self.buffers = [self.external(b["uri"]).read_bytes() for b in self.doc["buffers"]]
        self.lights = []
        self.sun = None
        self.masks = {}
        self.triangles, self.uvs, self.materials = [], [], []
        self.primitive_ranges = []
        self.triangle_count = 0
        for root in self.doc["scenes"][self.doc.get("scene", 0)]["nodes"]:
            self.visit(root, np.eye(4))
        self.lights.sort(key=lambda entry: entry[0]["type"] == "spot")
        self.triangles = np.concatenate(self.triangles)
        self.uvs = np.concatenate(self.uvs)
        self.materials = np.concatenate(self.materials)
        self.buffers.clear()
        self.scene = EmbreeScene()
        self.mesh = TriangleMesh(self.scene, self.triangles)
        print(f"{len(self.triangles)} solid/masked triangles, {len(self.lights)} lights", flush=True)

    def external(self, uri):
        path = (self.root / unquote(uri)).resolve()
        if not path.is_relative_to(self.root):
            raise ValueError(f"Asset outside scene directory: {uri}")
        return path

    def read(self, index):
        item = self.doc["accessors"][index]
        if "sparse" in item or item.get("normalized"):
            raise ValueError(f"Unsupported Bistro accessor {index}")
        view = self.doc["bufferViews"][item["bufferView"]]
        dtype = np.dtype({5121: "u1", 5123: "<u2", 5125: "<u4", 5126: "<f4"}[item["componentType"]])
        n = {"SCALAR": 1, "VEC2": 2, "VEC3": 3}[item["type"]]
        return np.ndarray((item["count"], n), dtype, self.buffers[view["buffer"]],
                          view.get("byteOffset", 0) + item.get("byteOffset", 0),
                          (view.get("byteStride", n * dtype.itemsize), dtype.itemsize))

    def visit(self, index, parent):
        node = self.doc["nodes"][index]
        world = parent @ transform(node)
        key = "KHR_lights_punctual"
        light = node.get("extensions", {}).get(key)
        if light is not None:
            source = self.doc["extensions"][key]["lights"][light["light"]]
            axis = world[:3, 2].astype("f")
            axis /= max(np.linalg.norm(axis), 1e-8)
            if source["type"] == "directional" and self.sun is None:
                self.sun = axis
            if source["type"] in ("point", "spot"):
                position = world[:3, 3].astype("f")
                self.lights.append((source, position, -axis))
        if "mesh" in node and "skin" not in node:
            for prim in self.doc["meshes"][node["mesh"]]["primitives"]:
                if prim.get("mode", 4) != 4:
                    continue
                mid = prim["material"]
                mat = self.doc["materials"][mid]
                if mat.get("alphaMode") == "BLEND":
                    continue
                attr = prim["attributes"]
                pos = self.read(attr["POSITION"])
                ids = self.read(prim["indices"]) if "indices" in prim else np.arange(len(pos))
                ids = ids.reshape(-1, 3)
                uv = self.read(attr["TEXCOORD_0"]) if "TEXCOORD_0" in attr else np.zeros((len(pos), 2))
                self.triangles.append((pos @ world[:3, :3].T + world[:3, 3])[ids].astype("f"))
                self.uvs.append(uv[ids].astype("f"))
                self.materials.append(np.full(len(ids), mid, dtype=np.int32))
                self.primitive_ranges.append((mid, self.triangle_count, self.triangle_count + len(ids)))
                self.triangle_count += len(ids)
                if mat.get("alphaMode") == "MASK" and mid not in self.masks:
                    factor, tex = base_material(mat)
                    alpha = np.full((1, 1), 255, dtype="u1")
                    if tex is not None:
                        image = self.doc["textures"][tex["index"]]["source"]
                        with Image.open(self.external(self.doc["images"][image]["uri"])) as src:
                            alpha = np.asarray(src.convert("RGBA").getchannel("A"))
                    self.masks[mid] = alpha * (factor[3] / 255.0) < mat.get("alphaCutoff", 0.5)
        for child in node.get("children", []):
            self.visit(child, world)

    def trace(self, origins, directions, surface=False):
        """Continue through masked texels, keeping distances relative to each original ray."""
        distance = np.full(len(directions), 128.0, dtype="f")
        if surface:
            triangle = np.full(len(directions), -1, dtype=np.int32)
            coords = np.zeros((len(directions), 2), dtype="f")
        active = np.arange(len(distance))
        previous = np.zeros_like(distance)
        for _ in range(16):
            rays = directions[active]
            starts = origins[active] + previous[active, None] * rays
            hit = self.scene.run(starts, rays, output=1)
            valid = hit["primID"] >= 0
            active = active[valid]
            if not len(active):
                break
            ids = hit["primID"][valid]
            mids = self.materials[ids]
            t = hit["tfar"][valid] + previous[active]
            skip = np.zeros(len(ids), dtype=bool)
            for mid, mask in self.masks.items():
                rows = mids == mid
                if not rows.any():
                    continue
                a, b, c = self.uvs[ids[rows]].transpose(1, 0, 2)
                uv = a + (b - a) * hit["u"][valid][rows, None] + (c - a) * hit["v"][valid][rows, None]
                x, y = ((uv % 1.0) * mask.shape[::-1]).astype(int).T
                skip[rows] = mask[y % mask.shape[0], x % mask.shape[1]]
            distance[active[~skip]] = t[~skip]
            if surface:
                triangle[active[~skip]] = ids[~skip]
                coords[active[~skip], 0] = hit["u"][valid][~skip]
                coords[active[~skip], 1] = hit["v"][valid][~skip]
            active = active[skip]
            if not len(active):
                break
            previous[active] = t[skip] + 0.0005
        return (distance, triangle, coords) if surface else distance


def octahedral_rays(side):
    y, x = (np.mgrid[:side, :side] + 0.5) * (2.0 / side) - 1.0
    z = 1.0 - np.abs(x) - np.abs(y)
    rays = np.stack([np.where(z < 0, np.sign(x) * (1 - np.abs(y)), x),
                     np.where(z < 0, np.sign(y) * (1 - np.abs(x)), y), z], -1).reshape(-1, 3)
    return (rays / np.linalg.norm(rays, axis=1, keepdims=True)).astype("f")


def local_depth(scene, size):
    if not 0 < len(scene.lights) <= 256:
        raise ValueError("Expected 1–256 local lights")
    # A one-texel border stores the signed position as two non-negative RGB texels.
    # The shader checks it before trusting depth after scene edits or light reordering.
    side = size - 2
    rays = octahedral_rays(side)
    atlas = np.zeros((16 * size, 16 * size, 3), dtype="f")
    for index, (light, position, _) in enumerate(scene.lights):
        row, column = divmod(index, 16)
        tile = atlas[row * size:(row + 1) * size, column * size:(column + 1) * size]
        tile[0, 0], tile[0, 1] = np.maximum(position, 0), np.maximum(-position, 0)
        tile[0, 2] = (1, size, 1 if light["type"] == "point" else 2)
        start = scene.light_endpoint
        depth = scene.trace(position + start * rays, rays) + start
        tile[1:-1, 1:-1, 0] = depth.reshape(side, side)
    return atlas


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scene", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--tile-size", type=int, default=128, choices=(64, 128, 256))
    parser.add_argument("--lamp-materials", nargs=2, metavar=("GLASS", "BULB"),
                        help="Bake enclosed upright bulb profiles for two named glTF materials")
    parser.add_argument("--probes", action="store_true", help="Bake a two-bounce irradiance volume")
    parser.add_argument("--local-probes", type=Path, help="Add interior and street captures to the volume")
    parser.add_argument("--rays", type=int, default=256, choices=(64, 128, 256, 512, 1024))
    parser.add_argument("--origin", type=float, nargs=3, default=(-40, -1, -16))
    parser.add_argument("--spacing", type=float, default=1.5)
    parser.add_argument("--rt-bias", type=float, default=0.001, help="Match HybridRT rt_bias for local visibility")
    args = parser.parse_args()
    scene = StaticScene(args.scene, args.rt_bias)
    args.output.mkdir(parents=True, exist_ok=True)
    depth = local_depth(scene, args.tile_size)
    if args.lamp_materials:
        from frontier_lamps import bake_lamps
        count = bake_lamps(scene, depth, args.tile_size, *args.lamp_materials)
        print(f"{count} enclosed lamp profiles", flush=True)
    write_hdr(args.output / "local_depth.ktx2", depth)
    del depth
    if args.probes or args.local_probes:
        from frontier_probes import bake
        atlas = bake(scene, args.origin, args.spacing, args.rays, octahedral_rays(6))
        if args.local_probes:
            from frontier_local_probes import append_captures
            boxes = json.loads(args.local_probes.read_text(encoding="utf-8"))
            atlas = append_captures(scene, atlas, boxes, octahedral_rays(512))
        write_hdr(args.output / "irradiance.ktx2", atlas)


if __name__ == "__main__":
    main()
