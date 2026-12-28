"""Check the diffuse surface mask and EV convention on synthetic linear buffers."""
import sys
from pathlib import Path
import unittest
from unittest.mock import patch

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "blender"))
import frontier_calibration as calibration


class CalibrationTests(unittest.TestCase):
    def setUp(self):
        self.images = {k: np.zeros((20, 24, 3), dtype="f") for k in
                       ("Normal", "Roughness", "ViewDepth", "F0", "Transmission", "Metallic",
                        *calibration.LIGHTS)}
        self.images["Normal"][:] = [0.5, 1, 0.5]
        self.images["ViewDepth"][:] = 10
        self.images["Roughness"][:] = 0.7

    def test_occlusion_edges_and_non_diffuse_pixels(self):
        self.images["ViewDepth"][:, 10:] = 3
        self.images["Transmission"][5, 5] = 0.9
        self.images["Normal"][10, 15] = [1, 0.5, 0.5]
        self.images["Emission"][15, 18] = 1
        self.images["Roughness"][8, 3] = 0.2
        mask = calibration.diffuse_mask(self.images.__getitem__)
        self.assertFalse(mask[:, 9:11].any())
        for y, x in ((5, 5), (10, 15), (15, 18), (8, 3)):
            self.assertFalse(mask[y, x])
            self.assertFalse(mask[y, x + 1])
        self.assertTrue(mask[5, 18])

    def test_ev_sign_and_sparse_regions(self):
        def registered(path, reference, mode, vb, channel):
            if channel != "Beauty":
                return self.images[channel]
            value = dict(PathTracing=0.2, DiagnosticRaster=0.4, HybridRT=0.1)[mode]
            return np.full_like(self.images["Normal"], value)

        regions = {"flat": np.s_[:, :], "small": np.s_[:4, :4]}
        with patch.object(calibration, "manifest", return_value=dict(converged=True, spp=256)), \
             patch.object(calibration, "registered", registered), patch.object(calibration, "REGIONS", regions):
            result = calibration.compare(Path(), Path(), Path())
        for vb in ("0", "1"):
            row = result["flat-" + vb]
            self.assertAlmostEqual(row["raster_minus_hybrid_ev"], 2)
            self.assertAlmostEqual(row["relative_to_pt_ev"]["HybridRT"], -1)
            self.assertFalse(row["within_0_3_ev"])
            self.assertEqual(result["small-" + vb]["status"], "insufficient coverage")
            self.assertNotIn("within_0_3_ev", result["small-" + vb])


if __name__ == "__main__":
    unittest.main()
