import unittest

import numpy as np

from frontier_quality_sampling import statistics


class SamplingTests(unittest.TestCase):
    @staticmethod
    def frames(*values):
        return np.asarray(values, dtype=float)[:, None, None, None]

    def test_pair_matches_half_squared_difference(self):
        a, b = self.frames(1, 3), self.frames(3, 1)
        self.assertEqual(statistics([a, b]), dict(mean=2, single=2, integrated=0))

    def test_variance_between_seeds(self):
        runs = [self.frames(x, x + 2) for x in (1, 2, 3)]
        self.assertEqual(statistics(runs), dict(mean=3, single=1, integrated=1))

    def test_duplicate_late_stream(self):
        a, b = self.frames(1, 2), self.frames(2, 3)
        with self.assertRaisesRegex(ValueError, "duplicate"):
            statistics([a, b, a])
