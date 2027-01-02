"""Regression tests for QProfiler command traffic estimates."""
import itertools
import unittest

import qp_traffic as traffic


class IntegrationTests(unittest.TestCase):
    def test_shared_latches(self):
        # The first sample is only an anchor. The next three are rates.
        points = [(i * 100, i * 100 + 20, {"x": m * 1e9})
                  for i, m in enumerate([99, 3, 7, 1])]
        low, mid, high = traffic.integrate(points, 0, 3, "x")
        self.assertAlmostEqual(mid, 1100)
        totals = []
        for stamps in itertools.product(*(p[:2] for p in points)):
            totals.append(sum((b - a) * r for a, b, r in zip(stamps, stamps[1:], (3, 7, 1))))
        self.assertAlmostEqual(low, min(totals))
        self.assertAlmostEqual(high, max(totals))

    def test_uniform_rate(self):
        # Interior timing error cancels completely for a constant rate.
        points = [(i * 20, i * 20 + 4, {"x": 1e9}) for i in range(6)]
        self.assertEqual(traffic.integrate(points, 1, 4, "x"), (56, 60, 64))

    def test_invalid_windows(self):
        points = [(1, 3, {"x": 4}), (5, 6, {"x": -5})]
        for args in [(0, 0, "x"), (0, 2, "x"), (0, 1, "x"), (0, 1, "missing")]:
            with self.assertRaises(ValueError):
                traffic.integrate(points, *args)

    def test_gap_must_contain_both_api_timestamps(self):
        # Command is 100..200. Neighboring commands end at 60 and start at 250.
        starts = [50, 63, 90, 125, 170, 195, 230, 245]
        ends = [55, 70, 99, 136, 183, 218, 240, 260]
        self.assertEqual(traffic.brackets(starts, ends, 60, 100, 200, 250, 2), (1, 6))
        self.assertIsNone(traffic.brackets(starts, ends, 62, 100, 200, 250, 2))
        self.assertIsNone(traffic.brackets(starts, ends, 60, 100, 200, 241, 2))
        self.assertIsNone(traffic.brackets(starts, ends, 60, 100, 200, 250, 16))

    def test_missing_neighbors_and_device_traffic(self):
        # Only command two has verified neighbors on both sides.
        points = [(1000 + i, 1002 + i, {traffic.RATES["read_bytes"]: 1e9})
                  for i in (5, 15, 40, 70, 95)]
        commands = [(0, 10), (20, 65), (80, 90)]
        frames = [dict(frame=i, mode=11, vs="a", fs="b", command_switch_ms=0.2) for i in (1, 2, 3)]
        epoch = dict(guard_ns=1, max_clock_error_ns=1, offset_ns=1000)
        rows, info = traffic.estimate(points, commands, frames, epoch)
        self.assertEqual(info["excluded"], {"unverified_neighbor": 2})
        self.assertEqual(info["programs"], [dict(probe_mode=11, vs="a", fs="b", matched=3, included=1)])
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual((row["frame"], row["first_read"], row["last_read"]), (2, 1, 3))
        self.assertEqual(row["read_bytes"], 55)
        self.assertEqual(row["probe_mode"], 11)
        self.assertAlmostEqual(row["window_ms"], row["lead_ms"] + row["command_ms"] + row["lag_ms"])
        self.assertEqual(row["switch_ms"], .2)  # Device-wide, no synthetic subtraction.
        with self.assertRaisesRegex(ValueError, "No isolated"):
            traffic.estimate(points, commands, frames[1:], epoch)
        with self.assertRaisesRegex(ValueError, "No isolated"):
            traffic.estimate(points, commands, frames, dict(epoch, max_clock_error_ns=6))
        with self.assertRaisesRegex(ValueError, "memory rate"):
            traffic.estimate([(1, 2, {"frequency": 9})], commands, frames, epoch)

    def test_window_padding_and_exact_boundary(self):
        starts = [52, 101, 202]
        ends = [98, 199, 248]
        self.assertEqual(traffic.brackets(starts, ends, 50, 100, 200, 250, 2), (0, 2))
        self.assertIsNone(traffic.brackets(starts, ends, 50, 100, 200, 250, 3))
        with self.assertRaises(ValueError):
            traffic.brackets(starts, ends, 50, 100, 200, 250, -1)

    def test_consecutive_frames_share_only_an_anchor(self):
        points = [(i, i + 1, {traffic.RATES["read_bytes"]: 1e9}) for i in (14, 25, 34, 45, 54)]
        commands = [(0, 10), (20, 30), (40, 50), (60, 70)]
        frames = [dict(frame=i, vs=str(i), fs="b", mode=0, command_switch_ms=0) for i in range(1, 5)]
        rows, info = traffic.estimate(points, commands, frames,
                                      dict(guard_ns=2, max_clock_error_ns=1, offset_ns=0))
        self.assertEqual(rows[0]["last_read"], rows[1]["first_read"])
        self.assertEqual(sum(row["read_bytes"] for row in rows), 40)
        self.assertEqual([record["included"] for record in info["programs"]], [0, 1, 1, 0])


if __name__ == "__main__":
    unittest.main()
