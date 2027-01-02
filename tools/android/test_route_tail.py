import math
import unittest

from route_tail import analyze, recurrence, split_times
from tile_route import POST_EVENTS


def frame(index, gpu, elapsed=None):
    elapsed = index / 60 if elapsed is None else elapsed
    return dict(frame=index, phase=elapsed % 120, elapsed=elapsed, gpu_ms=gpu)


def tracked(index, gpu):
    row = frame(index, gpu)
    row.update(switch_min_ms=1, opaque_net_ms=4, alpha_net_ms=1, lighting_net_ms=2,
               grassClear_net_ms=0.1, grassBlades_net_ms=0.7, grassSurface_net_ms=0.2,
               tile_net_ms=8.5)
    row.update({stage + "_net_ms": 0.25 for stage in POST_EVENTS})
    return row


class TailTests(unittest.TestCase):
    def test_frame_ids_and_missing_targets(self):
        rows = [frame(i, 14 if i in (1, 3, 7) else 12) for i in (1, 3, 6, 7)]
        result = recurrence(rows, "gpu_ms", 14, 6)
        self.assertEqual(result["eligible"], 1)
        self.assertEqual(result["repeats"], 1)
        self.assertAlmostEqual(result["median_elapsed_ms"], 100)
        self.assertEqual(recurrence(rows, "gpu_ms", 14, 5)["repeats"], 0)
        self.assertIsNone(recurrence(rows, "gpu_ms", 14, 12)["rate"])

    def test_same_clock_different_frame_rates(self):
        rows = [frame(i, 13, i / 30) for i in range(40)]
        result = analyze(rows, False)
        self.assertEqual(result["tails"], 40)
        self.assertEqual(result["paired"], 0)
        self.assertEqual(result["mean_delta_ms"], {})
        self.assertAlmostEqual(result["recurrence"]["gpu_ms"][5]["median_elapsed_ms"], 200)

    def test_direct_post_does_not_invent_a_present_timer(self):
        row = tracked(3, 14)
        row["direct_present"] = 1
        with self.assertRaises(ValueError):
            split_times(row)
        del row["Present_net_ms"]
        self.assertAlmostEqual(split_times(row)["post"], 1.5)
        del row["direct_present"]
        with self.assertRaises(ValueError):
            split_times(row)

    def test_components_close_to_frame_total(self):
        parts = split_times(tracked(1, 14))
        self.assertAlmostEqual(sum(parts.values()), 14)
        self.assertAlmostEqual(parts["grass"], 1)
        self.assertAlmostEqual(parts["tile_other"], 0.5)
        self.assertAlmostEqual(parts["outside"], 2.75)
        bad = tracked(1, 14)
        del bad["FinalColor_net_ms"]
        with self.assertRaises(ValueError):
            split_times(bad)

    def test_neighbors_exclude_other_tail_frames(self):
        rows = [tracked(i, 12 + i / 100) for i in range(1, 41)]
        for i in (15, 21, 27):
            rows[i]["gpu_ms"] = 14
            rows[i]["opaque_net_ms"] += 1
            rows[i]["tile_net_ms"] += 1
        summary = analyze(rows, True)
        self.assertEqual(summary["gpu_ms"]["p95"], 14)
        self.assertEqual(summary["paired"], 3)
        self.assertEqual(summary["recurrence"]["gpu_ms"][5]["repeats"], 2)
        self.assertEqual(summary["mean_delta_ms"]["opaque"], 1)
        self.assertIn("residual_ms", summary["recurrence"])
        self.assertAlmostEqual(sum(summary["mean_delta_ms"].values()), summary["mean_excess_ms"])

    def test_zero_switches_do_not_create_repeats(self):
        rows = [tracked(i, 13) for i in range(8)]
        for r in rows:
            r["switch_min_ms"] = 0
        result = analyze(rows, True)
        self.assertEqual(result["recurrence"]["switch_min_ms"][0]["eligible"], 0)

    def test_invalid_clocks_data_and_windows(self):
        for rows in ([], [frame(1, 11), frame(1, 12)], [frame(1, math.nan)],
                     [frame(1, 10, 119.8), frame(2, 12, 120.1)],
                     [frame(1, 11), frame(2, 12, 0.01)]):
            with self.assertRaises(ValueError):
                analyze(rows, False)
        with self.assertRaises(ValueError):
            analyze([frame(1, 12)], False, radius_ms=-5)
        with self.assertRaises(ValueError):
            analyze([tracked(1, 0.5)], True)


if __name__ == "__main__":
    unittest.main()
