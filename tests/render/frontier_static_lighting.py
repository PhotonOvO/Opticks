"""Small CPU fixtures for the Frontier static lighting baker."""
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from frontier_bake import StaticScene, local_depth, octahedral_rays


class StaticLightingTests(unittest.TestCase):
    def scene(self, alpha):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        path = Path(directory.name)
        triangle = np.array([[-2, -2, 0], [2, -2, 0], [0, 2, 0]], dtype="<f4")
        (path / "mesh.bin").write_bytes(triangle.tobytes())
        key = "KHR_lights_punctual"
        doc = {
            "buffers": [{"uri": "mesh.bin", "byteLength": 36}],
            "bufferViews": [{"buffer": 0, "byteLength": 36}],
            "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"}],
            "materials": [{"alphaMode": "MASK", "pbrMetallicRoughness": {"baseColorFactor": [1, 1, 1, alpha]}},
                          {}, {"alphaMode": "BLEND"}],
            "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "material": i}]} for i in range(3)],
            "extensions": {key: {"lights": [{"type": "spot"}, {"type": "point"}]}},
            "nodes": [
                {"mesh": 0, "translation": [0, 0, 1]},
                {"mesh": 1, "translation": [0, 0, 2]},
                {"mesh": 2, "translation": [0, 0, 0.5]},
                {"extensions": {key: {"light": 0}}},
                {"translation": [-4, 2, 0], "children": [5]},
                {"translation": [3, 0, 0], "extensions": {key: {"light": 1}}},
            ],
            "scenes": [{"nodes": [0, 1, 2, 3, 4]}],
        }
        asset = path / "test.gltf"
        asset.write_text(json.dumps(doc), encoding="utf-8")
        return StaticScene(asset)

    def test_masked_occluder_and_transparent_layer(self):
        origins = np.zeros((2, 3), dtype="f")
        rays = np.array([[0, 0, 1], [0, 0, -1]], dtype="f")
        for alpha, expected in [(0.0, 2.0), (1.0, 1.0)]:
            with self.subTest(alpha=alpha):
                depths = self.scene(alpha).trace(origins, rays)
                np.testing.assert_allclose(depths, [expected, 128], atol=1e-5)

    def test_world_positions_order_and_radial_depth(self):
        scene = self.scene(1.0)
        atlas = local_depth(scene, 64)
        np.testing.assert_array_equal(atlas[0, 0] - atlas[0, 1], [-1, 2, 0])
        np.testing.assert_array_equal(atlas[0, 2], [1, 64, 1])
        np.testing.assert_array_equal(atlas[0, 66], [1, 64, 2])
        rays = octahedral_rays(62).reshape(62, 62, 3)
        np.testing.assert_allclose(np.linalg.norm(rays, axis=2), 1, atol=1e-6)
        self.assertAlmostEqual(atlas[32, 96, 0] * rays[31, 31, 2], 1, places=5)
        self.assertGreater(atlas[1, 65, 0], 100)


if __name__ == "__main__":
    unittest.main()
