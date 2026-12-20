"""Stage the full Bistro mesh set with bounded texture dimensions for Android."""
import json
import math
import struct
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from urllib.parse import unquote

from PIL import Image


def prepare(source, destination):
    scene = json.loads((source / "bistro.gltf").read_bytes())
    destination.mkdir(parents=True, exist_ok=True)
    if [b["uri"] for b in scene["buffers"]] != ["bistro.bin"]:
        raise ValueError("Unexpected Bistro buffer layout")
    payload = bytearray((source / "bistro.bin").read_bytes())
    # Standard Bistro has a NaN normal at a duplicated seam vertex.
    def offset(index):
        accessor = scene["accessors"][index]
        view = scene["bufferViews"][accessor["bufferView"]]
        if (accessor["type"] != "VEC3" or accessor["componentType"] != 5126
                or view.get("byteStride", 12) != 12 or view["buffer"] != 0):
            raise ValueError("Unexpected Bistro vertex layout")
        return view.get("byteOffset", 0) + accessor.get("byteOffset", 0)

    for mesh in scene["meshes"]:
        for primitive in mesh["primitives"]:
            attributes = primitive["attributes"]
            if attributes.get("NORMAL") != 2907:
                continue
            normals = offset(2907)
            positions = offset(attributes["POSITION"])
            count = scene["accessors"][2907]["count"]
            if count != scene["accessors"][attributes["POSITION"]]["count"]:
                raise ValueError("Inconsistent Bistro vertex streams")
            valid = {}
            missing = []
            for i in range(count):
                position = bytes(payload[positions + 12*i:positions + 12*i + 12])
                normal = struct.unpack_from("<3f", payload, normals + 12*i)
                if all(map(math.isfinite, normal)):
                    valid.setdefault(position, normal)
                else:
                    missing.append((i, position))
            for i, position in missing:
                struct.pack_into("<3f", payload, normals + 12*i, *valid[position])
                print(f"Bistro: restored normal 2907[{i}] from coincident vertex")
    (destination / "bistro.bin").write_bytes(payload)

    def stage(item):
        index, image = item
        path = (source / unquote(image["uri"])).resolve()
        if not path.is_relative_to(source.resolve()):
            raise ValueError("Texture outside Bistro")
        name = f"tex{index:03}.png"
        with Image.open(path) as original:
            texture = original.convert("RGBA")
            texture.thumbnail((512, 512), Image.Resampling.LANCZOS)
            texture.save(destination / name, compress_level=2)
        image.update(uri=name, mimeType="image/png")

    with ThreadPoolExecutor(max_workers=6) as pool:
        list(pool.map(stage, enumerate(scene["images"])))
    (destination / "bistro.gltf").write_text(json.dumps(scene), encoding="utf-8")


if __name__ == "__main__":
    prepare(Path(sys.argv[1]), Path(sys.argv[2]))
