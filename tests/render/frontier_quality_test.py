"""Regression cases for the per-channel Bistro closure report."""
import json
import unittest

import numpy as np

from frontier_quality import compare_sum


class ClosureTests(unittest.TestCase):
    def test_dark_residual_behind_larger_in_tolerance_error(self):
        total = np.zeros((2, 3, 3), dtype=np.float32)
        total[0, 0, 0] = 1000
        total[1, 2, 1] = 0.00016689300537109375
        direct = np.zeros_like(total)
        direct[0, 0, 0] = 999
        indirect = np.zeros_like(total)
        indirect[1, 2, 1] = 0.00016617774963378906
        report = compare_sum(total, [direct, indirect])
        self.assertEqual(report["max_error"], 1)
        self.assertEqual(report["outside_half_tolerance"], 1)
        self.assertEqual(report["outlier_fraction"], 1 / total.size)
        worst = json.loads(json.dumps(report, allow_nan=False))["worst_outlier"]
        self.assertEqual((worst["x"], worst["y"], worst["channel"]), (2, 1, "G"))
        self.assertEqual(worst["terms"], [0, float(indirect[1, 2, 1])])
        self.assertEqual(worst["residual"], 7.152557373046875e-7)
        self.assertGreater(worst["residual"], worst["tolerance"])
        reverse = compare_sum(direct + indirect, [total])
        self.assertEqual(reverse["worst_outlier"]["residual"], -worst["residual"])

    def test_no_outlier_at_tolerance(self):
        total = np.zeros((1, 1, 3), dtype=np.float32)
        terms = [np.full_like(total, 3.0e-7)]
        report = compare_sum(total, terms)
        self.assertEqual(report["outside_half_tolerance"], 0)
        self.assertIsNone(report["worst_outlier"])


if __name__ == "__main__":
    unittest.main()
