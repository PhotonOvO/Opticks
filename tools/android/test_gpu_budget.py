import math
from pathlib import Path
import tempfile
import unittest

from gpu_budget import budget, read_samples


class BudgetTests(unittest.TestCase):
    def test_uniform_matches_headroom(self):
        result = budget([(i, 1) for i in range(1, 101)], 1, .25, 100)
        for name, base in [("p95", 95), ("p99", 99), ("max", 100)]:
            row = result[name]
            self.assertEqual(row["baseline_ms"], base)
            self.assertEqual(row["required_saving_ms_per_unit"], 1.25)
            self.assertEqual(row["added_cost_limit_ms_per_unit"],
                             100 - .25 - base if base < 100 else None)
            self.assertFalse(row["added_cost_unbounded"])

    def test_rank_reversal(self):
        # Slowest frame improves rapidly. Frame 19 sets the new maximum.
        pairs = [(5, 0)] * 18 + [(19, 1), (20, 10)]
        result = budget(pairs, 2, 0, 21)
        self.assertEqual(result["max"]["required_saving_ms_per_unit"], 1.)
        self.assertEqual(result["p95"]["required_saving_ms_per_unit"], .3)
        self.assertEqual(result["max"]["added_cost_limit_ms_per_unit"], .1)
        self.assertEqual(result["p95"]["added_cost_limit_ms_per_unit"], 2.)

    def test_sparse_and_infeasible(self):
        result = budget([(10, 0)] * 19 + [(16, 4)], 1, 0, 15)
        self.assertIsNone(result["p95"]["required_saving_ms_per_unit"])
        self.assertTrue(result["p95"]["added_cost_unbounded"])
        self.assertIsNone(result["max"]["added_cost_limit_ms_per_unit"])
        self.assertFalse(result["max"]["added_cost_unbounded"])
        self.assertEqual(result["over_limit"], 1)
        self.assertEqual(result["active"], 1)
        self.assertEqual(budget([(10, 0)], 0, 0, 10)["max"]["required_saving_ms_per_unit"], 0)
        self.assertIsNone(budget([(10, 0)], 0, 0, 9)["max"]["added_cost_limit_ms_per_unit"])

    def test_inverse_matches_direct_replay(self):
        pairs = [(7 + i % 6, i % 9) for i in range(101)]
        result = budget(pairs, 1, .25, 14)
        for name, rank in (("p95", 96), ("p99", 100), ("max", 101)):
            row = result[name]
            for sign, key, target in [(-1, "required_saving_ms_per_unit", row["target_ms"]),
                                      (1, "added_cost_limit_ms_per_unit", 14)]:
                def replay(rate):
                    return sorted(t + .25 + sign * w * rate for t, w in pairs)[rank - 1]
                rate = row[key]
                if rate is not None:
                    self.assertLessEqual(replay(rate), target + 1e-10)
                    self.assertGreater(replay(rate + sign * 1e-5), target)
                else:
                    self.assertGreater(replay(1e6 if sign < 0 else 0), target)

    def test_invalid_input(self):
        for pairs in [[], [(math.inf, 1)], [(0, 1)], [(3, math.nan)], [(3, -1)]]:
            with self.assertRaises(ValueError):
                budget(pairs)
        for args in [(-1, 0, 1), (0, -.1, 1), (0, 0, 0), (1, 0, math.nan)]:
            with self.assertRaises(ValueError):
                budget([(10, 1)], *args)

    def test_single_run(self):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / "route.csv"
            path.write_text("frame,gpu_ms,n\n11,8,0\n12,9,4\n", encoding="utf-8-sig")
            self.assertEqual(read_samples(path), [(8, 1), (9, 1)])
            self.assertEqual(read_samples(path, "n"), [(8, 0), (9, 4)])
            with self.assertRaises(ValueError):
                read_samples(path, "absent")
            for tail in ["13,9,1", "11,9,1", "12,9,", "12,9"]:
                path.write_text("frame,gpu_ms,n\n11,8,1\n" + tail, encoding="utf8")
                with self.assertRaises(ValueError):
                    read_samples(path, "n")
