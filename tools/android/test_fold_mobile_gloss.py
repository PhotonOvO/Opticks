"""The Android spec/gloss shortcut must fail closed for any non-white alpha."""
import importlib.util
import json
import struct
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

from fold_mobile_gloss import EXT, SLOT, fold_materials, fold_staged_scene, white_alpha


def chain():
    # Two levels. The test decoder uses each payload's first byte.
    data = bytearray(160)
    data[:12] = b"\xabKTX 20\xbb\r\n\x1a\n"
    struct.pack_into("<9I", data, 12, 165, 1, 2, 2, 0, 0, 1, 2, 0)
    for level, start in enumerate((144, 128)):
        struct.pack_into("<3Q", data, 80 + 24 * level, start, 16, 16)
        data[start] = 255
    return bytes(data)


def check_alpha(block, width, height):
    return block[0] == 255


class GlossTests(unittest.TestCase):
    @unittest.skipUnless(importlib.util.find_spec("astc_encoder"), "requires astc-encoder-py")
    def test_staged_scene_with_astc_blocks(self):
        def block(alpha):
            # LDR void-extent block, arbitrary RGB and a constant 16-bit alpha.
            return bytes.fromhex("fc fd ff ff ff ff ff ff") + struct.pack("<4H", 0, 32768, 1, alpha)

        with TemporaryDirectory() as tmp:
            folder = Path(tmp)
            doc = {"materials": [], "textures": [], "images": []}
            for i, alpha in enumerate((65535, 65500)):
                name = f"ml{i}.mobile.ktx2"
                (folder / name).write_bytes(chain()[:128] + block(alpha) + block(65535))
                doc["materials"].append({"extensions": {EXT: {SLOT: {"index": i}}}})
                doc["textures"].append({"source": i})
                doc["images"].append({"uri": name})
            path = folder / "bistro.gltf"
            path.write_text(json.dumps(doc), encoding="utf-8")
            self.assertEqual(fold_staged_scene(path), 1)
            del doc["materials"][0]["extensions"][EXT][SLOT]
            self.assertEqual(json.loads(path.read_bytes()), doc)
            self.assertEqual(fold_staged_scene(path), 0)

    def test_every_level(self):
        calls = []

        def check(block, width, height):
            calls.append((width, height))
            return check_alpha(block, width, height)

        self.assertTrue(white_alpha(chain(), check))
        self.assertCountEqual(calls, [(2, 2), (1, 1)])
        for offset in (128, 144):
            data = bytearray(chain())
            data[offset] = 254
            self.assertFalse(white_alpha(data, check_alpha))

    def test_bad_format_or_missing_blocks(self):
        for field, value in ((12, 166), (28, 1), (32, 1), (36, 6), (40, 1), (44, 2), (56, 500),
                             (80, 128), (88, 32), (104, 32)):
            data = bytearray(chain())
            struct.pack_into("<I", data, field, value)
            self.assertFalse(white_alpha(data, check_alpha))
        self.assertFalse(white_alpha(chain()[:-1], check_alpha))

    def test_swizzled_alpha_is_not_folded(self):
        data = bytearray(chain())
        data[128:128] = struct.pack("<I", 16) + b"KTXswizzle\0rgbr\0" + bytes(12)
        struct.pack_into("<II", data, 56, 128, 20)
        struct.pack_into("<Q", data, 80, 176)
        struct.pack_into("<Q", data, 104, 160)
        self.assertFalse(white_alpha(data, check_alpha))
        data[146] = ord("a")
        self.assertTrue(white_alpha(data, check_alpha))

    def test_material_scope_and_reuse(self):
        def material(**extra):
            return {"extensions": {EXT: {SLOT: {"index": 0}, "glossinessFactor": 0.7}}, **extra}

        doc = {"materials": [material(), material(alphaMode="MASK"), material(alphaMode="BLEND"),
                             material(pbrMetallicRoughness={"metallicRoughnessTexture": {"index": 1}}),
                             {"normalTexture": {"index": 0}}],
               "textures": [{"source": 0}], "images": [{"uri": "ml004.mobile.ktx2"}]}
        calls = []
        with TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / doc["images"][0]["uri"]).write_bytes(chain())
            self.assertEqual(fold_materials(doc, path, lambda *args: calls.append(1) or True), 2)
            self.assertEqual(len(calls), 2)
            self.assertEqual(fold_materials(doc, path, check_alpha), 0)
        for mat in doc["materials"][:2]:
            self.assertEqual(mat["extensions"][EXT], {"glossinessFactor": 0.7})
        for mat in doc["materials"][2:4]:
            self.assertIn(SLOT, mat["extensions"][EXT])
        self.assertEqual(doc["materials"][4]["normalTexture"]["index"], 0)
