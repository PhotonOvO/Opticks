"""Asset-independent tests for the Bistro paving generator."""
from pathlib import Path
import struct
import tempfile
import unittest

import numpy as np

from prepare_bistro_grass import PER_METRE, SEED, blades, tufts, scatter, write_color


class GrassTests(unittest.TestCase):
    slope = np.array([[[0., 0., 0.], [0., 0., 1.], [1., .2, 0.]],
                      [[1., .2, 0.], [0., 0., 1.], [1., .2, 1.]]])

    def test_shared_edge_and_overlapping_road(self):
        roots, area = scatter(self.slope, np.random.default_rng(SEED))
        self.assertEqual(len(roots), PER_METRE**2)
        self.assertAlmostEqual(area, np.sqrt(1.04))
        np.testing.assert_allclose(roots[:, 1], roots[:, 0]*.2)
        both = np.concatenate([self.slope[::-1], self.slope - [0, .25, 0]])
        again, _ = scatter(both, np.random.default_rng(SEED))
        np.testing.assert_allclose(again, roots)

    def test_exclude_empty_half_and_reject_walls(self):
        roots, _ = scatter(self.slope[:1], np.random.default_rng(SEED))
        self.assertTrue((roots[:, 0]+roots[:, 2] <= 1).all())
        with self.assertRaises(ValueError):
            scatter(self.slope[..., [1, 0, 2]], np.random.default_rng(SEED))

    def test_patch_record(self):
        rng = np.random.default_rng(SEED)
        roots, _ = scatter(self.slope, rng)
        data = tufts(roots, rng)
        self.assertEqual(data.itemsize, 28)
        np.testing.assert_allclose(data["root"], roots)
        self.assertTrue((data["cell"] < 16).all())
        self.assertTrue((data["height"] > 0).all())
        self.assertTrue((np.hypot(data["dx"], data["dz"]) <= .18).all())

    def test_cutout_mips(self):
        atlas = blades(np.random.default_rng(SEED))
        cells = atlas[..., 3].reshape(4, 128, 4, 128)
        coverage = (cells > .35*255).mean(axis=(1, 3))
        self.assertTrue(((coverage > .12) & (coverage < .7)).all())
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "grass.ktx2"
            write_color(path, atlas)
            blob = path.read_bytes()
            for level in range(10):
                offset, size, raw = struct.unpack_from("<3Q", blob, 80+24*level)
                self.assertEqual(size, 4*(512 >> level)**2)
                self.assertEqual(size, raw)
                self.assertLessEqual(offset+size, len(blob))


if __name__ == "__main__":
    unittest.main()
