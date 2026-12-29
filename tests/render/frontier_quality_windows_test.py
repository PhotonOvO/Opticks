"""Independent checks for the MetalFX overlapping energy calibration."""
import unittest

import numpy as np


def distribute(measured, prior):
    """Scatter each clipped window directly, without tiling or padding."""
    result = np.zeros_like(measured)
    h, w = result.shape
    for y in range(-4, h):
        for x in range(-4, w):
            region = np.s_[max(0, y):y+5, max(0, x):x+5]
            total = prior[region].sum()
            contribution = (prior[region] * (measured[region].sum() / total)
                            if total > 1e-8 else measured[region])
            result[region] += contribution / 25
    return result


def gather(measured, prior):
    """Model the lane indexing, zero halo and two barriers in the shader."""
    h, w = measured.shape
    output = np.zeros_like(prior)
    for oy in range(0, h, 8):
        for ox in range(0, w, 8):
            tile = np.zeros((256, 2))
            weights = np.empty((144, 2))
            for lane in range(64):
                for i in range(lane, 256, 64):
                    y, x = oy + i // 16 - 4, ox + i % 16 - 4
                    if 0 <= y < h and 0 <= x < w:
                        tile[i] = measured[y, x], prior[y, x]
            for lane in range(64):
                for i in range(lane, 144, 64):
                    base = i // 12 * 16 + i % 12
                    a, b = sum(tile[base + y * 16:base + y * 16 + 5].sum(axis=0)
                               for y in range(5))
                    weights[i] = (a / b, 0) if b > 1e-8 else (0, 1)
            for y in range(min(8, h - oy)):
                for x in range(min(8, w - ox)):
                    scale, fallback = weights.reshape(12, 12, 2)[y:y+5, x:x+5].sum(axis=(0, 1))
                    p = oy + y, ox + x
                    output[p] = (prior[p] * scale + measured[p] * fallback) / 25
    return output


class EnergyWindows(unittest.TestCase):
    def test_clipped_partial_groups(self):
        rng = np.random.default_rng(1729)
        for shape in ((1, 1), (1, 13), (7, 8), (8, 9), (15, 19), (24, 16)):
            with self.subTest(shape=shape):
                measured = rng.random(shape)
                measured[-1, -1] = 1024
                prior = rng.random(shape)
                prior[:6, :6] = 0
                result = gather(measured, prior)
                np.testing.assert_allclose(result, distribute(measured, prior), atol=1e-12)
                self.assertAlmostEqual(result.sum(), measured.sum(), places=9)

    def test_constant_and_missing_support(self):
        measured = np.full((9, 11), .375)
        for prior in (np.zeros_like(measured), np.ones_like(measured)):
            np.testing.assert_allclose(gather(measured, prior), measured)
