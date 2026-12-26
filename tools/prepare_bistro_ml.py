"""Build a separate Bistro ML runtime asset; never edit the source dataset."""
import argparse
import json
import shutil
import struct
from pathlib import Path
from urllib.parse import unquote

import numpy as np


def repair(scene, data):
    def stream(index):
        a = scene["accessors"][index]
        v = scene["bufferViews"][a["bufferView"]]
        if v["buffer"] != 0 or "sparse" in a:
            raise ValueError("Unexpected Bistro accessor")
        dtype = {5123: "<u2", 5125: "<u4", 5126: "<f4"}[a["componentType"]]
        width = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[a["type"]]
        item = np.dtype(dtype).itemsize
        stride = v.get("byteStride", item * width)
        return np.ndarray((a["count"], width), dtype, data,
                          v.get("byteOffset", 0) + a.get("byteOffset", 0),
                          (stride, item))

    fixed = {}
    for mesh in scene["meshes"]:
        for p in mesh["primitives"]:
            attrs = p["attributes"]
            normal, tangent = stream(attrs["NORMAL"]), stream(attrs["TANGENT"])
            bad_n = ~np.isfinite(normal).all(axis=1)
            bad_t = ~np.isfinite(tangent).all(axis=1)
            if not (bad_n.any() or bad_t.any()):
                continue
            if p.get("mode", 4) != 4:
                raise ValueError("Expected triangle list")
            pos = stream(attrs["POSITION"]).astype(float)
            uv = stream(attrs["TEXCOORD_0"]).astype(float)
            tri = stream(p["indices"]).reshape(-1, 3)
            a, b, c = tri.T
            ab, ac = pos[b] - pos[a], pos[c] - pos[a]
            u, v = uv[b] - uv[a], uv[c] - uv[a]
            det = u[:, 0]*v[:, 1] - u[:, 1]*v[:, 0]
            inv = np.divide(1., det, out=np.zeros_like(det), where=np.abs(det) > 1e-12)

            def accumulate(values):
                total = np.zeros_like(pos)
                for corner in tri.T:
                    np.add.at(total, corner, values)
                return total

            ns = accumulate(np.cross(ab, ac))
            ts = accumulate((ab*v[:, 1:] - ac*u[:, 1:])*inv[:, None])
            bs = accumulate((ac*u[:, :1] - ab*v[:, :1])*inv[:, None])
            for i in np.flatnonzero(bad_n | bad_t):
                if bad_n[i]:
                    n = ns[i]
                    if np.linalg.norm(n) < 1e-12:
                        matches = np.flatnonzero((pos == pos[i]).all(axis=1) & ~bad_n)
                        if not matches.size:
                            raise ValueError(f"No usable normal for vertex {i}")
                        n = normal[matches[0]]
                    normal[i] = n / np.linalg.norm(n)
                if bad_t[i]:
                    n = normal[i].astype(float)
                    n /= np.linalg.norm(n)
                    t = ts[i] - n*np.dot(n, ts[i])
                    if np.linalg.norm(t) < 1e-12:
                        t = np.cross(n, np.eye(3)[np.argmin(np.abs(n))])
                    t /= np.linalg.norm(t)
                    tangent[i] = [*t, -1 if np.dot(np.cross(n, t), bs[i]) < 0 else 1]
            for key, mask in (("NORMAL", bad_n), ("TANGENT", bad_t)):
                if mask.any():
                    if not np.isfinite(stream(attrs[key])).all():
                        raise ValueError(f"Invalid repaired {key}")
                    fixed[attrs[key]] = int(mask.sum())
    return fixed


def mobile_mips(data, limit=512):
    """Keep existing ASTC blocks and metadata, repack the smaller levels losslessly."""
    if data[:12] != b"\xabKTX 20\xbb\r\n\x1a\n":
        raise ValueError("Missing KTX2 identifier")
    fmt, size, w, h, depth, layers, faces, levels, scheme = struct.unpack_from("<9I", data, 12)
    block = {157: 4, 158: 4, 165: 6, 166: 6}[fmt]
    if (size, depth, layers, faces, scheme) != (1, 0, 0, 1, 0) or levels != max(w, h).bit_length():
        raise ValueError("Expected unwrapped ASTC 2D with full mip chain")
    skip = max(0, levels - limit.bit_length())
    result = bytearray(data[:80]) + bytearray(24*(levels-skip))
    struct.pack_into("<2I", result, 20, max(1, w >> skip), max(1, h >> skip))
    struct.pack_into("<I", result, 40, levels-skip)
    for field in (48, 56):
        start, length = struct.unpack_from("<II", data, field)
        if length:
            if start + length > len(data):
                raise ValueError("Invalid KTX2 metadata")
            struct.pack_into("<I", result, field, len(result))
            result.extend(data[start:start+length])
    for mip in reversed(range(skip, levels)):
        start, length, raw = struct.unpack_from("<3Q", data, 80 + mip*24)
        x, y = (max(1, dim >> mip) for dim in (w, h))
        expected = ((x+block-1)//block)*((y+block-1)//block)*16
        if length != expected or raw != expected or start + length > len(data):
            raise ValueError("Invalid ASTC level")
        result.extend(bytes(-len(result) % 16))
        struct.pack_into("<3Q", result, 80 + (mip-skip)*24, len(result), length, raw)
        result.extend(data[start:start+length])
    return result


def prepare(source, dest, mobile, mobile_max_size=512):
    if dest.resolve().is_relative_to(source.resolve()):
        raise ValueError("Use a separate output directory")
    scene = json.loads((source / "bistro.gltf").read_bytes())
    if [b["uri"] for b in scene["buffers"]] != ["bistro.bin"]:
        raise ValueError("Unexpected buffer layout")
    data = bytearray((source / "bistro.bin").read_bytes())
    fixed = repair(scene, data)
    print("Repaired vertices", sum(fixed.values()), fixed, flush=True)
    dest.mkdir(parents=True, exist_ok=True)
    (dest / "bistro.bin").write_bytes(data)
    images, mapping = [], {}
    for tex in scene["textures"]:
        tex.get("extensions", {}).pop("MSFT_texture_dds", None)
        old = tex["source"]
        if old not in mapping:
            idx = len(images)
            mapping[old] = idx
            path = Path(unquote(scene["images"][old]["uri"]))
            suffix = ".mobile.ktx2" if mobile else ".ktx2"
            src = (source / path.with_suffix(suffix)).resolve()
            if not src.is_relative_to(source.resolve()):
                raise ValueError("Image outside scene")
            name = f"ml{idx:03}{suffix}"
            if mobile:
                (dest / name).write_bytes(mobile_mips(src.read_bytes(), mobile_max_size))
            else:
                shutil.copyfile(src, dest / name)
            images.append({"uri": name, "mimeType": "image/ktx2"})
        tex["source"] = mapping[old]
    scene["images"] = images
    scene["extensionsUsed"].remove("MSFT_texture_dds")
    (dest / "bistro.gltf").write_text(json.dumps(scene, allow_nan=False), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("dest", type=Path)
    parser.add_argument("--mobile", action="store_true")
    parser.add_argument("--mobile-max-size", type=int, choices=(256, 512), default=512)
    args = parser.parse_args()
    if not args.mobile and args.mobile_max_size != 512:
        parser.error("--mobile-max-size requires --mobile")
    prepare(args.source, args.dest, args.mobile, args.mobile_max_size)
