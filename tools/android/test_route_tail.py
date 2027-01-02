import math
import unittest

from route_tail import analyze, opaque_peaks, recurrence, split_times, switch_controls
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


def clocked(index, gpu, switch=0, mhz=710):
    row = tracked(index, gpu)
    row.update(switch_min_ms=switch, switch_max_ms=switch, command_min_mhz=mhz,
               command_max_mhz=mhz, command_mhz=mhz, samples=2)
    return row


class PeakTests(unittest.TestCase):
    def test_need_same_clock_neighbors_and_separate_missing_samples(self):
        rows = [dict(clocked(i, 13), opaque_switch_ms=0, tail_switch_ms=0,
                     opaque_peak_fragments_per_second=250e6) for i in range(1, 11)]
        rows[4].update(opaque_peak_fragments_per_second=1e9, opaque_net_ms=4.7, gpu_ms=13.8, tail_switch_ms=.5)
        rows[0]["samples"] = 1
        rows[1]["opaque_switch_ms"] = .1
        rows[2].pop("opaque_peak_fragments_per_second")
        rows[7].update(command_min_mhz=765, command_max_mhz=765, command_mhz=765)
        report = opaque_peaks(rows, 1000, 250)
        self.assertEqual(report["skipped"], dict(no_peak=1, switched=1, insufficient_controls=2))
        self.assertEqual(report["below"]["frames"], 5)
        self.assertEqual(report["at_or_above"]["with_tail_switch"], 1)
        self.assertAlmostEqual(report["at_or_above"]["median_opaque_delta_ms"], .7)
        flagged, = [r for r in report["pairs"] if r["high"]]
        self.assertEqual(flagged["frame"], 5)
        self.assertEqual(flagged["controls"], 7)
        self.assertAlmostEqual(rows[4]["gpu_ms"], 13.8)
        self.assertEqual(opaque_peaks(rows, 1000, 1)["pairs"], [])

    def test_no_pseudo_zero_for_old_captures_or_invalid_threshold(self):
        with self.assertRaisesRegex(ValueError, "peak"):
            opaque_peaks([clocked(1, 12)], 1000)
        for threshold in (0, -1, math.inf, math.nan):
            with self.assertRaises(ValueError):
                opaque_peaks([dict(clocked(1, 12), opaque_peak_fragments_per_second=2)], threshold)


class SwitchControlTests(unittest.TestCase):
    def test_interpolates_by_time_and_subtracts_switch_once(self):
        rows = [clocked(1, 12), clocked(2, 13.75, 0.5), clocked(4, 15)]
        group = switch_controls(rows, 0.2)
        self.assertEqual(group["eligible"], 1)
        pair, = group["switched"]
        self.assertEqual((pair["before"], pair["frame"], pair["after"]), (1, 2, 4))
        self.assertAlmostEqual(pair["gpu_delta_ms"], 0.75)
        self.assertAlmostEqual(pair["residual_delta_ms"], 0.25)
        self.assertAlmostEqual(sum(pair["stage_delta_ms"].values()), 0.25)

    def test_needs_clean_controls_on_both_sides(self):
        for bad in (dict(samples=1), dict(command_max_mhz=716), dict(switch_max_ms=0.3),
                    dict(switch_min_ms=0.1, switch_max_ms=0.1)):
            rows = [clocked(1, 12), clocked(2, 13, 0.5), clocked(3, 12)]
            rows[0].update(bad)
            self.assertEqual(switch_controls(rows, 0.2)["switched"], [])
        rows = [clocked(1, 12), clocked(2, 13, 0.5), clocked(13, 12)]
        self.assertFalse(switch_controls(rows, 0.2)["switched"])

    def test_joint_clock_range_and_unswitched_check(self):
        rows = [clocked(1, 12, mhz=708), clocked(2, 13), clocked(3, 12, mhz=712)]
        self.assertFalse(switch_controls(rows, 0.2)["clean"])
        rows[0] = clocked(1, 12)
        pair, = switch_controls(rows, 0.2)["clean"]
        self.assertAlmostEqual(pair["residual_delta_ms"], 1)
        for threshold in (0, -1, math.nan):
            with self.assertRaises(ValueError):
                switch_controls(rows, threshold)

    def test_rejects_inverted_bounds_and_skips_uncertain_switch(self):
        rows = [clocked(1, 12), clocked(2, 13, 0.5), clocked(3, 12)]
        rows[1]["switch_max_ms"] = math.nextafter(0.5, 0)
        self.assertEqual(switch_controls(rows, 0.2)["eligible"], 1)
        rows[1]["switch_max_ms"] = 0.6
        self.assertEqual(switch_controls(rows, 0.2)["eligible"], 0)
        rows[1]["switch_max_ms"] = 0.4
        with self.assertRaises(ValueError):
            switch_controls(rows, 0.2)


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

    def test_present_boundary_can_contain_an_already_counted_switch(self):
        row = tracked(3, 11.75)
        row.update({stage + "_boundary_ms": 0 for stage in POST_EVENTS})
        row["Present_boundary_ms"] = 1.1
        row["Present_net_ms"] += 1.1
        parts = split_times(row)
        self.assertAlmostEqual(parts["post"], 1.75)
        self.assertAlmostEqual(parts["observed_switch"], 1)
        self.assertAlmostEqual(parts["outside"], .5)
        self.assertAlmostEqual(sum(parts.values()), row["gpu_ms"])
        row["FinalColor_boundary_ms"] = .5
        with self.assertRaises(ValueError):
            split_times(row)
        row.pop("FinalColor_boundary_ms")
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
