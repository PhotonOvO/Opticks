"""Small CPU fixtures for the Frontier static lighting baker."""
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from frontier_bake import StaticScene, local_depth, octahedral_rays
from frontier_probes import DiffuseMaterials, integrate, local_radiance, sphere_directions
from frontier_local_probes import encode_box, append_captures
from frontier_cafe import add_fixtures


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

    def test_cafe_rig_preserves_indices_and_cannot_stack(self):
        key = "KHR_lights_punctual"
        original = [{"type": kind} for kind in (["point"] * 100 + ["spot"] * 31 + ["directional"])]
        doc = {"extensions": {key: {"lights": original.copy()}},
               "scenes": [{"nodes": [0]}], "nodes": [{"camera": 0}]}
        add_fixtures(doc)
        lights = doc["extensions"][key]["lights"]
        self.assertEqual(lights[:len(original)], original)
        self.assertEqual(len(lights), 147)
        self.assertEqual(doc["nodes"][0], {"camera": 0})
        self.assertEqual(doc["scenes"][0]["nodes"], list(range(16)))
        for index, node in enumerate(doc["nodes"][1:], 132):
            self.assertEqual(node["extensions"][key]["light"], index)
            self.assertEqual(lights[index]["type"], "point")
        with self.assertRaises(ValueError):
            add_fixtures(doc)

    def test_probe_box_and_inward_axis(self):
        box = dict(kind="window", anchor=[-2, 1, 0], forward=[0, 3], half_extent=[1, 2, 0.07], inside=0.5)
        point, header = encode_box(box)
        np.testing.assert_allclose(point, [-2, 1, 0.5])
        np.testing.assert_array_equal(header[0] - header[1], box["anchor"])
        np.testing.assert_array_equal(header[2], [0.5, 1.0, 1.0])
        for invalid in (dict(forward=[0, 0]), dict(inside=0.01), dict(half_extent=[1, -1, 1])):
            with self.assertRaises(ValueError):
                encode_box(dict(box, **invalid))

    def test_capture_storage_keeps_first_hit_emission_and_misses_separate(self):
        scene = self.scene(1.0)
        scene.lights = []
        scene.sun = np.array([0, 0, -1], dtype="f")
        scene.doc["materials"][0]["emissiveFactor"] = [1, 0.5, 0]
        box = dict(kind="reflection", anchor=[0, 0, 0], forward=[0, 1], half_extent=[2, 2, 2], inside=0)
        atlas = append_captures(scene, np.zeros((1024, 1024, 3), dtype="f"), [box], octahedral_rays(512))
        self.assertEqual(atlas.shape, (2048, 1024, 3))
        np.testing.assert_array_equal(atlas[7, 3], [1, 1, 256])
        np.testing.assert_allclose(atlas[1152, 640], [1, 0.5, 0])
        self.assertAlmostEqual(atlas[1152, 896, 0], 1.0, places=3)
        self.assertEqual(atlas[1024, 768, 1], 1)
        np.testing.assert_array_equal(atlas[1024, 0], 0.0)

    def test_thin_glass_only_bounces_the_diffuse_remainder(self):
        scene = self.scene(1.0)
        material = scene.doc["materials"][0]
        material["pbrMetallicRoughness"]["metallicFactor"] = 0
        material["extensions"] = {"KHR_materials_transmission": {"transmissionFactor": 0.9}}
        np.testing.assert_allclose(DiffuseMaterials(scene).factors[0], 0.096, atol=1e-6)

    def test_light_housing_blocks_direct_and_bounce(self):
        # A 2 cm gap behind the opaque plane must not let light through.
        scene = self.scene(1.0)
        light = {"type": "point", "range": 4.0}
        scene.lights = [(light, np.array([0, 0, 0.98], dtype="f"), None)]
        atlas = local_depth(scene, 64)
        self.assertAlmostEqual(atlas[32, 32, 0], 0.02, places=4)
        result = local_radiance(scene, np.array([[0, 0, 1.5]], dtype="f"),
                                np.array([[0, 0, -1]], dtype="f"))
        np.testing.assert_array_equal(result, 0.0)

    def test_sky_and_sun_transport_are_separate(self):
        scene = self.scene(1.0)
        scene.lights = []
        scene.sun = np.array([0, 0, -1], dtype="f")
        scene.doc["materials"][0]["pbrMetallicRoughness"]["metallicFactor"] = 0
        origins = np.zeros((2, 3), dtype="f")
        rays = np.array([[0, 0, 1], [0, 0, -1]], dtype="f")
        depth, sky, sun, local = integrate(scene, DiffuseMaterials(scene), origins, rays,
                                          np.random.default_rng(1))
        np.testing.assert_allclose(depth, [1.0, 6.0])
        np.testing.assert_allclose(sky[0], 0.96)
        np.testing.assert_allclose(sky[1], 1.0)
        np.testing.assert_allclose(sun[0], 0.96 / np.pi, rtol=1e-6)
        np.testing.assert_array_equal(sun[1], 0.0)
        np.testing.assert_array_equal(local, 0.0)
        np.testing.assert_allclose(np.linalg.norm(sphere_directions(256), axis=1), 1, atol=1e-6)

    def test_bounce_respects_occlusion_and_inverse_square_falloff(self):
        scene = self.scene(1.0)
        light = {"type": "point", "range": 4, "intensity": 1}
        position = np.array([0, 0, 0], dtype="f")
        scene.lights = [(light, position, np.array([0, 0, 1], dtype="f"))]
        points = np.array([[0, 0, -1], [0, 0, -2], [0, 0, 1.5]], dtype="f")
        normals = np.array([[0, 0, 1], [0, 0, 1], [0, 0, -1]], dtype="f")
        result = local_radiance(scene, points, normals)
        np.testing.assert_allclose(result[0], (1 - 0.25**4)**2 / np.pi, rtol=1e-6)
        np.testing.assert_allclose(result[1], (1 - 0.5**4)**2 / (4 * np.pi), rtol=1e-6)
        np.testing.assert_array_equal(result[2], 0.0)


if __name__ == "__main__":
    unittest.main()
