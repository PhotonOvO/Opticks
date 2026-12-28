"""CPU checks for the optional West after-rain materials."""
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from frontier_rain import PAVING, SG, prepare, rain_maps, relief


class PavingTests(unittest.TestCase):
    def setUp(self):
        # A cosine height field has positive tangent-space normal X on
        # the descending slope. Its lowest point crosses the UV seam.
        x = np.arange(64) * (2 * np.pi / 64)
        self.normal = np.full((32, 64, 4), 255, dtype="uint8")
        self.normal[:, :, 0] = np.rint(127.5 - 36 * np.sin(x))
        self.normal[:, :, 1] = 128
        self.base = np.full_like(self.normal, 128)

    def test_lower_grout_pools_and_preserves_alpha(self):
        height = relief(self.normal[:, :, :3] * (2 / 255) - 1)
        self.assertLess(height[:, 0].max(), -1)
        self.assertGreater(height[:, 32].min(), 1)
        diffuse, normal, gloss = rain_maps(self.base, self.normal, 0)
        self.assertGreater(gloss[:, 0, 3].mean(), gloss[:, 32, 3].mean() + 100)
        self.assertLess(diffuse[:, 0, 0].mean(), diffuse[:, 32, 0].mean())
        self.assertLess(abs(float(normal[0, 4, 0]) - 127.5), abs(float(self.normal[0, 4, 0]) - 127.5))
        np.testing.assert_array_equal(diffuse[:, :, 3], self.base[:, :, 3])
        np.testing.assert_array_equal(normal[:, :, 3], self.normal[:, :, 3])
        np.testing.assert_array_equal(gloss[:, :, :3], 255)
        self.assertLessEqual(gloss[:, :, 3].max(), 222)
        self.assertGreaterEqual(gloss[:, :, 3].min(), 81)

    def test_variant_shares_sources_and_does_not_stack(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            path = root / "west.gltf"
            Image.fromarray(self.base).save(root / "base.png")
            Image.fromarray(self.normal).save(root / "normal.png")
            doc = dict(images=[dict(uri="base.png"), dict(uri="normal.png")],
                       textures=[dict(source=0), dict(source=1)], materials=[
                           dict(name=name, alphaMode="OPAQUE", normalTexture=dict(index=1),
                                extensions={SG: dict(diffuseTexture=dict(index=0))})
                           for name in (*PAVING, "unrelated")])
            path.write_text(json.dumps(doc), encoding="utf-8")
            result = prepare(path)
            wet = json.loads(result.read_bytes())
            self.assertEqual(json.loads(path.read_bytes()), doc)
            self.assertEqual(wet["materials"][-1], doc["materials"][-1])
            self.assertEqual(wet["materials"][2]["extensions"], wet["materials"][3]["extensions"])
            self.assertEqual(len(wet["images"]), 8)
            for image in wet["images"]:
                self.assertTrue((root / image["uri"]).is_file())
            with self.assertRaises(FileExistsError):
                prepare(path)
            with self.assertRaises(ValueError):
                prepare(result)
            self.assertFalse((root / "west-rain-rain").exists())


if __name__ == "__main__":
    unittest.main()
