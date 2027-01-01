"""Fold constant gloss samples in a staged Bistro ML Android tile scene only."""
import argparse
import json
import re
import struct
from pathlib import Path

EXT = "KHR_materials_pbrSpecularGlossiness"
SLOT = "specularGlossinessTexture"


def white_alpha(data, decode):
    """Restrict the proof to the exact 2D linear ASTC 6x6 layout used in Bistro."""
    if len(data) < 80 or data[:12] != b"\xabKTX 20\xbb\r\n\x1a\n":
        return False
    fmt, size, w, h, depth, layers, faces, levels, scheme = struct.unpack_from("<9I", data, 12)
    if (fmt, size, depth, layers, faces, scheme) != (165, 1, 0, 0, 1, 0):
        return False
    if not (0 < w <= 1024 and 0 < h <= 1024 and levels == max(w, h).bit_length()):
        return False
    end = 80 + 24 * levels
    if end > len(data) or any(struct.unpack_from("<2Q", data, 64)):
        return False
    for field in (48, 56):
        start, length = struct.unpack_from("<II", data, field)
        if not length:
            if start:
                return False
            continue
        if start < end or start + length > len(data):
            return False
        end = start + length
        if field == 56:
            while start < end:
                if start + 4 > end:
                    return False
                n, = struct.unpack_from("<I", data, start)
                start += 4
                if not n or start + n > end:
                    return False
                entry = data[start:start+n]
                if entry.startswith(b"KTXswizzle\0") and entry.rstrip(b"\0") != b"KTXswizzle\0rgba":
                    return False
                start += (n + 3) & ~3
            if start != end:
                return False

    # KTX2 stores the smallest level first. Never infer constancy from mip 0.
    for level in reversed(range(levels)):
        x, y = max(w >> level, 1), max(h >> level, 1)
        offset, n, raw = struct.unpack_from("<3Q", data, 80 + level * 24)
        required = ((x + 5) // 6) * ((y + 5) // 6) * 16
        if n != raw or n != required or offset < end or offset + n > len(data):
            return False
        if not decode(data[offset:offset+n], x, y):
            return False
        end = offset + n
    return True


def fold_materials(doc, folder, decode):
    # materialMetalRough(workflow == 1) uses just the alpha of this map.
    # Missing maps use white. Keep the gloss factor and all shared textures.
    changes = 0
    checked = {}
    for material in doc.get("materials", []):
        if material.get("alphaMode", "OPAQUE") not in ("OPAQUE", "MASK"):
            continue
        if "metallicRoughnessTexture" in material.get("pbrMetallicRoughness", {}):
            continue
        surface = material.get("extensions", {}).get(EXT, {})
        index = surface.get(SLOT, {}).get("index")
        textures = doc.get("textures", [])
        if type(index) is not int or not 0 <= index < len(textures):
            continue
        tex = textures[index]
        source = tex.get("source")
        images = doc.get("images", [])
        if tex.get("extensions") or type(source) is not int or not 0 <= source < len(images):
            continue
        uri = images[source].get("uri", "")
        if not re.fullmatch(r"ml[0-9]+\.mobile\.ktx2", uri):
            continue
        if uri not in checked:
            checked[uri] = white_alpha((folder / uri).read_bytes(), decode)
        if checked[uri]:
            del surface[SLOT]
            changes += 1
    return changes


def fold_staged_scene(path):
    import astc_encoder as astc
    import numpy as np

    context = astc.ASTCContext(astc.ASTCConfig(
        astc.ASTCProfile.LDR, 6, 6, flags=astc.ASTCConfigFlags.DECOMPRESS_ONLY))

    def decode(blocks, w, h):
        # An 8-bit readback can round near-white to 255.
        image = astc.ASTCImage(astc.ASTCType.F32, w, h)
        result = context.decompress(blocks, image, astc.ASTCSwizzle())
        pixels = np.frombuffer(result.data, dtype=np.float32).reshape(h, w, 4)
        return np.isfinite(pixels).all() and (pixels[:, :, 3] == 1.0).all()

    scene = json.loads(path.read_bytes())
    count = fold_materials(scene, path.parent, decode)
    if count:
        path.write_text(json.dumps(scene, separators=(",", ":"), allow_nan=False, ensure_ascii=False),
                        encoding="utf-8")
    return count


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("staged_gltf", type=Path)
    print("Folded white gloss inputs", fold_staged_scene(parser.parse_args().staged_gltf))
