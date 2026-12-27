"""Bake linear HDR environment and a box-projected reflection probe for Android."""
import json
import struct
import sys
from pathlib import Path
from urllib.parse import unquote

import numpy as np
import OpenEXR
from PIL import Image
from embreex.mesh_construction import TriangleMesh
from embreex.rtcore_scene import EmbreeScene


def write_hdr(path, image):
    """RGBA16F KTX2, tightly packed mip chain, smallest mip stored first."""
    h, w = image.shape[:2]
    mips = []
    while True:
        rgba = np.ones((*image.shape[:2], 4), dtype="<f2")
        rgba[..., :3] = np.clip(np.nan_to_num(image), 0, 65504)
        mips.append(rgba.tobytes())
        if image.shape[:2] == (1, 1):
            break
        for axis in (0, 1):
            if image.shape[axis] > 1:
                image = (np.take(image, range(0, image.shape[axis], 2), axis)
                         + np.take(image, range(1, image.shape[axis], 2), axis)) * .5
    # Khronos basic descriptor: RGBSDA, BT.709, linear, signed floating channels.
    dfd = struct.pack("<I2I4B4B8B", 92, 0, (88 << 16) | 2, 1, 1, 1, 0,
                      0, 0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 0)
    for i, channel in enumerate((0, 1, 2, 15)):
        dfd += struct.pack("<HBBIff", i*16, 15, 0xc0 | channel, 0, -1., 1.)
    write_ktx2(path, w, h, 97, 2, dfd, mips)


def write_ktx2(path, w, h, vk_format, type_size, dfd, mips):
    """Uncompressed RGBA levels, largest first in the index, smallest first on disk."""
    count = len(mips)
    header = b"\xabKTX 20\xbb\r\n\x1a\n" + struct.pack(
        "<13I2Q", vk_format, type_size, w, h, 0, 0, 1, count, 0, 80+24*count, len(dfd), 0, 0, 0, 0)
    out = bytearray(header + bytes(24*count) + dfd)
    out.extend(bytes(-len(out) % 8))
    for level in reversed(range(count)):
        out.extend(bytes(-len(out) % (4 * type_size)))
        size = len(mips[level])
        struct.pack_into("<QQQ", out, 80+24*level, len(out), size, size)
        out.extend(mips[level])
    path.write_bytes(out)


def transform(node):
    if "matrix" in node:
        return np.array(node["matrix"]).reshape(4, 4).T
    x, y, z, w = node.get("rotation", [0, 0, 0, 1])
    m = np.eye(4)
    m[:3, :3] = np.array([
        [1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w)],
        [2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w)],
        [2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y)]
    ]) * node.get("scale", [1]*3)
    m[:3, 3] = node.get("translation", [0]*3)
    return m


def scene_triangles(path, *, static_opaque=False):
    doc = json.loads(path.read_bytes())

    def external(uri):
        p = (path.parent / unquote(uri)).resolve()
        if not p.is_relative_to(path.parent.resolve()):
            raise ValueError("External asset outside scene")
        return p

    buffers = [external(b["uri"]).read_bytes() for b in doc["buffers"]]

    def read(idx):
        a = doc["accessors"][idx]
        view = doc["bufferViews"][a["bufferView"]]
        dt = np.dtype({5121: "u1", 5123: "<u2", 5125: "<u4", 5126: "<f4"}[a["componentType"]])
        n = {"SCALAR": 1, "VEC2": 2, "VEC3": 3}[a["type"]]
        return np.ndarray((a["count"], n), dt, buffers[view["buffer"]],
                          view.get("byteOffset", 0)+a.get("byteOffset", 0),
                          (view.get("byteStride", dt.itemsize*n), dt.itemsize))

    triangles, mapping, materials = [], [], []

    def visit(idx, parent):
        node = doc["nodes"][idx]
        world = parent @ transform(node)
        if "mesh" in node and not (static_opaque and ("skin" in node or node.get("name") == "DanceActor")):
            for p in doc["meshes"][node["mesh"]]["primitives"]:
                if p.get("mode", 4) != 4 or "material" not in p:
                    continue
                if static_opaque and doc["materials"][p["material"]].get("alphaMode", "OPAQUE") != "OPAQUE":
                    continue
                attr = p["attributes"]
                v = read(attr["POSITION"])
                ids = read(p["indices"]).reshape(-1, 3) if "indices" in p else np.arange(len(v)).reshape(-1, 3)
                uv = read(attr["TEXCOORD_0"]) if "TEXCOORD_0" in attr else np.zeros((len(v), 2))
                triangles.append((v @ world[:3, :3].T + world[:3, 3])[ids].astype("f"))
                mapping.append(uv[ids].astype("f"))
                materials.append(np.full(len(ids), p["material"], dtype=np.int32))
        for child in node.get("children", []):
            visit(child, world)

    for root in doc["scenes"][doc.get("scene", 0)]["nodes"]:
        visit(root, np.eye(4))
    tri, uv, mids = map(np.concatenate, (triangles, mapping, materials))
    return doc, external, tri, uv, mids


def capture(path, center, sky):
    doc, external, tri, uv, mids = scene_triangles(path)
    scene = EmbreeScene()
    mesh = TriangleMesh(scene, tri)
    h, w = sky.shape[:2]
    y, x = np.mgrid[:h, :w]
    yaw = ((x+.5)/w-.5)*2*np.pi
    pitch = (.5-(y+.5)/h)*np.pi
    dirs = np.stack([np.cos(pitch)*np.cos(yaw), np.sin(pitch),
                     np.cos(pitch)*np.sin(yaw)], -1).reshape(-1, 3).astype("f")
    origin = np.broadcast_to(np.asarray(center, dtype="f"), dirs.shape).copy()
    hits = scene.run(origin, dirs)
    mask = hits >= 0
    indices = hits[mask]
    a, b, c = tri[indices].transpose(1, 0, 2)
    ab, ac = b-a, c-a
    ray = dirs[mask]
    cross = np.cross(ray, ac)
    dot = lambda left, right: np.sum(left*right, axis=1)
    det = dot(ab, cross)
    inv = np.divide(1., det, out=np.zeros_like(det), where=np.abs(det)>1e-12)
    delta = origin[mask]-a
    u, v = dot(delta, cross)*inv, dot(ray, np.cross(delta, ab))*inv
    coords = (uv[indices]*np.stack([1-u-v, u, v], axis=1)[..., None]).sum(axis=1) % 1.
    normals = np.cross(ab, ac)
    normals /= np.maximum(np.linalg.norm(normals, axis=1, keepdims=True), 1e-8)
    normals[dot(normals, ray)>0] *= -1
    direct = np.maximum(normals @ [-.172, .818, .549], 0)
    result = sky.copy()
    surface = np.empty_like(ray)

    def sample(texture, texcoords):
        if not texture:
            return 1.
        source = doc["textures"][texture["index"]]["source"]
        with Image.open(external(doc["images"][source]["uri"])) as img:
            img.thumbnail((256, 256))
            rgb = np.array(img.convert("RGB")) / 255.
        return rgb[(texcoords[:, 1]*img.height).astype(int) % img.height,
                   (texcoords[:, 0]*img.width).astype(int) % img.width]**2.2

    for mid in np.unique(mids[indices]):
        selected = mids[indices] == mid
        mat = doc["materials"][mid]
        ext = mat.get("extensions", {})
        pbr = ext.get("KHR_materials_pbrSpecularGlossiness", mat.get("pbrMetallicRoughness", {}))
        factor = pbr.get("diffuseFactor", pbr.get("baseColorFactor", [1]*4))
        albedo = sample(pbr.get("diffuseTexture", pbr.get("baseColorTexture")), coords[selected])
        emit = np.array(mat.get("emissiveFactor", [0]*3)) * ext.get(
            "KHR_materials_emissive_strength", {}).get("emissiveStrength", 1)
        surface[selected] = (np.asarray(factor[:3])*albedo*(.2+direct[selected,None])
                             + emit*sample(mat.get("emissiveTexture"), coords[selected]))
    result.reshape(-1, 3)[mask] = surface
    print(f"Probe: {len(tri)} triangles, {len(indices)}/{len(hits)} hits")
    return result


def main(root, output, model):
    output.mkdir(parents=True, exist_ok=True)
    with OpenEXR.File(str(root / "texture/environment/lilienstein_4k.exr")) as source:
        channels = source.channels()
        rgb = channels.get("RGB", channels.get("RGBA")).pixels[..., :3].astype("f")
    if rgb.shape[:2] != (2048, 4096):
        raise ValueError("Expected a 4096x2048 panorama")
    sky = np.ascontiguousarray(rgb.reshape(512, 4, 1024, 4, 3).mean((1, 3)))
    # The sun is evaluated analytically with CSM. Keep its hot core out of
    # both indirect integrals so sparse convolution samples cannot repeat it.
    peak = np.maximum(sky.max(axis=2, keepdims=True), 1e-6)
    sky *= np.minimum(1., np.percentile(peak, 99.9) / peak)
    write_hdr(output / "environment.ktx2", sky)
    center, extent = {
        "GLTF_Bistro_ML/bistro": ((-17, 2.4, 8), (12, 7, 13)),
        "GLTF_Bistro/bistro": ((-13, 2, 0), (13, 7, 14)),
        "Sponza/Sponza": ((0, 2, 0), (14, 8, 6)),
    }[model]
    sky = np.ascontiguousarray(sky.reshape(256, 2, 512, 2, 3).mean((1, 3)))
    probe = capture(root / "scene" / (model+".gltf"), center, sky)
    write_hdr(output / "probe.ktx2", probe)
    (output / "probe.txt").write_text(" ".join(map(str, (*center, *extent))))


if __name__ == "__main__":
    main(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3])
