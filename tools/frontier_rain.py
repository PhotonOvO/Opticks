"""Prepare a separate after-rain Bistro West fixture using the existing glTF SG workflow."""
import argparse
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from urllib.parse import unquote

import numpy as np
from PIL import Image


# Wet street and leaf variants share the same paving texture. Other users of
# a given texture (e.g. vertical trim) must retain the original material.
PAVING = {
    "LMBR_000016c_Cobblestone_Small_01": 0.0,
    "LMBR_000016b_Cobblestone_Big_01": 0.0,
    "LMBR_0000163_Cobblestone_02_Wet": 0.22,
    "LMBR_0000168_Cobblestone_Wet_Leaves": 0.22,
}
SG = "KHR_materials_pbrSpecularGlossiness"


def relief(normal):
    """Integrate the tile's normal slopes. Screen out low-frequency normal-map drift."""
    h, w = normal.shape[:2]
    x = 2 * np.pi * np.fft.rfftfreq(w)
    y = 2 * np.pi * np.fft.fftfreq(h)[:, None]
    slopes = normal[:, :, :2] / np.maximum(normal[:, :, 2:], 0.3)
    divergence = x * np.fft.rfft2(slopes[:, :, 0]) + y * np.fft.rfft2(slopes[:, :, 1])
    height = np.fft.irfft2(1j * divergence / (x * x + y * y + 0.06**2), s=(h, w), axes=(0, 1))
    return (height / max(height.std(), 1e-5)).astype("f")


def smooth(t):
    t = np.clip(t, 0, 1)
    return t * t * (3 - 2 * t)


def rain_maps(base, normal, extra_water):
    if base.shape != normal.shape or base.shape[-1] != 4:
        raise ValueError("Expected matching RGBA paving maps")
    n = normal[:, :, :3].astype("f") * (2.0 / 255) - 1
    height = relief(n)
    # Broad periodic variations keep the waterline continuous across UV repeats.
    h, w = height.shape
    x = np.arange(w, dtype="f") * (2 * np.pi / w)
    y = np.arange(h, dtype="f")[:, None] * (2 * np.pi / h)
    level = (0.34 * np.sin(x + 2*y) + 0.24 * np.cos(2*x - y + 2)
             + 0.13 * np.cos(5*x + 3*y) + 0.07 * np.sin(11*y - 6*x) + extra_water)
    depth = level - height
    damp = smooth((depth + 1.3) / 1.65)
    pool = smooth((depth - 0.1) / 0.85)
    # Wet stone darkens most in the crevices. Flatten submerged normals so
    # high-frequency stone detail cannot turn pooled water into sparkling facets.
    diffuse = base.copy()
    srgb = base[:, :, :3].astype("f") / 255
    linear = np.where(srgb <= 0.04045, srgb / 12.92, ((srgb + 0.055) / 1.055)**2.4)
    linear *= (1 - 0.22 * damp - 0.15 * pool)[:, :, None]
    diffuse[:, :, :3] = np.rint(255 * np.where(linear <= 0.0031308, 12.92 * linear,
                                                1.055 * linear**(1/2.4) - 0.055))
    n[:, :, :2] *= (1 - 0.24 * damp - 0.73 * pool)[:, :, None]
    n /= np.maximum(np.linalg.norm(n, axis=2, keepdims=True), 1e-6)
    surface = normal.copy()
    surface[:, :, :3] = np.rint((n + 1) * 127.5)
    gloss = np.full_like(base, 255)
    # The SG alpha channel is linear. Keep some roughness even in standing water.
    gloss[:, :, 3] = np.rint((0.32 + 0.29 * damp + 0.26 * pool) * 255)
    return diffuse, surface, gloss


def prepare(scene):
    scene = scene.resolve()
    target = scene.with_name(scene.stem + "-rain.gltf")
    directory = target.with_suffix("")
    if directory.exists() or target.exists():
        raise FileExistsError(f"Rain fixture already exists at {target}")
    doc = json.loads(scene.read_bytes())
    materials = {m.get("name"): m for m in doc["materials"]}
    if not PAVING.keys() <= materials.keys():
        raise ValueError("Expected Bistro West paving materials")

    def pixels(index):
        uri = doc["images"][doc["textures"][index]["source"]]["uri"]
        source = (scene.parent / unquote(uri)).resolve()
        if not source.is_relative_to(scene.parent):
            raise ValueError(f"Texture outside scene directory: {uri}")
        with Image.open(source) as image:
            return np.asarray(image.convert("RGBA"))

    with TemporaryDirectory(dir=scene.parent) as scratch:
        path = Path(scratch)
        cache = {}
        for name, water in PAVING.items():
            mat = materials[name]
            spec = mat["extensions"][SG]
            if "specularGlossinessTexture" in spec or mat["alphaMode"] != "OPAQUE":
                raise ValueError(f"Expected the original West material for {name}")
            base = spec["diffuseTexture"]["index"]
            normal = mat["normalTexture"]["index"]
            key = (base, normal, water)
            if key not in cache:
                maps = rain_maps(pixels(base), pixels(normal), water)
                ids = []
                for suffix, index, texels in zip(("diff", "normal", "sg"), (base, normal, base), maps):
                    filename = f"{len(cache)}-{suffix}.png"
                    Image.fromarray(texels).save(path / filename)
                    ids.append(len(doc["textures"]))
                    doc["textures"].append(dict(doc["textures"][index], source=len(doc["images"])))
                    doc["images"].append({"uri": f"{directory.name}/{filename}"})
                cache[key] = ids
            diffuse_id, normal_id, sg_id = cache[key]
            spec["diffuseTexture"]["index"] = diffuse_id
            mat["normalTexture"]["index"] = normal_id
            spec.update(specularFactor=[0.0204] * 3, glossinessFactor=1.0,
                        specularGlossinessTexture={"index": sg_id})
        # Publish only after every source has been read and validated.
        directory.mkdir()
        for texture in path.iterdir():
            texture.rename(directory / texture.name)
        with target.open("x", encoding="utf-8") as output:
            json.dump(doc, output, ensure_ascii=False, separators=(",", ":"))
    return target


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scene", type=Path)
    print(prepare(parser.parse_args().scene))
