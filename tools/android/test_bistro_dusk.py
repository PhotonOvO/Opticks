"""Small, asset-independent checks for the optional Android Bistro ML bake."""
import tempfile
import unittest
from pathlib import Path

import numpy as np

from bake_bistro_dusk import albedo_mip, integrate, slice_origins


class DuskTests(unittest.TestCase):
    def test_grid_centers(self):
        np.testing.assert_allclose(slice_origins(0)[0], [-45.75, .25, -27.75])
        np.testing.assert_allclose(slice_origins(15)[-1], [17.75, 15.25, 35.75])

    def test_sky_and_indirect_color(self):
        from embreex.mesh_construction import TriangleMesh
        from embreex.rtcore_scene import EmbreeScene
        origins = np.array([[0, 2, 0], [0, 0, 0]], dtype="f")
        colors = np.asarray([[.7, .2, .04]], dtype="f")
        scene = EmbreeScene()
        ceiling = TriangleMesh(scene, np.array([[[-400, 1, -400], [400, 1, -400], [0, 1, 400]]], dtype="f"))
        sky, shaded = integrate(scene, origins, colors)
        np.testing.assert_allclose(sky, 1.06, atol=1.e-5)
        np.testing.assert_allclose(shaded, .30 + .45*colors[0], atol=1.e-5)
        self.assertIsNotNone(ceiling)

    def test_reject_invalid_texture(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "invalid.ktx2"
            path.write_bytes(b"invalid")
            with self.assertRaises(ValueError):
                albedo_mip(path)


if __name__ == "__main__":
    unittest.main()
