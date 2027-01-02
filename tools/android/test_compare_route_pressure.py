import csv
import json
import tempfile
import unittest
from pathlib import Path

from compare_route_pressure import compare, load_route, match_routes, scene_seconds
from qp_timeline import FREQ


def sample(frame, phase, mhz=765, duration=4):
    return dict(frame=frame, phase=phase, elapsed=phase, vs="a", fs="b", gpu_ms=duration + 9,
                opaque_net_ms=duration, switch_min_ms=.8, samples=3,
                command_min_mhz=mhz - .25, command_max_mhz=mhz + .25,
                command_mhz=mhz, opaque_samples=1, opaque_switch_ms=0, **{FREQ: mhz})


class CompareRoutePressureTest(unittest.TestCase):
    def test_scene_breakdown_keeps_global_matches_and_marks_missing_counters(self):
        left = [sample(i, t) for i, t in enumerate((61.999, 62.3, 62.7, 64.1))]
        right = [sample(i, t, duration=3) for i, t in enumerate((62.001, 62.3, 62.7, 64.1))]
        right[1].update(opaque_switch_ms=.5)
        right[2].update(command_min_mhz=600, command_max_mhz=600, command_mhz=600)
        pairs = match_routes(left, right, 8.34)
        rows, _ = compare(pairs, 3)
        result = scene_seconds(pairs, rows, 61.5, 64.25)
        self.assertEqual([r["second"] for r in result], [61, 62, 63, 64])
        self.assertEqual([r["matched"] for r in result], [1, 2, 0, 1])
        self.assertEqual([r["same_frequency"] for r in result], [1, 1, 0, 1])
        self.assertEqual([r["opaque_counters"] for r in result], [1, 0, 0, 1])
        self.assertEqual(result[1]["same_delta_opaque_net_ms"], -1.)
        self.assertNotIn("same_delta_gpu_ms", result[2])
        self.assertNotIn("baseline_" + FREQ, result[1])
        self.assertEqual(result[3]["baseline_" + FREQ], 765)

    def test_scene_breakdown_uses_paired_counter_denominators(self):
        metric = "% Texture Fetch Stall"
        left = [sample(i, 66 + i / 60) for i in range(3)]
        right = [sample(i, 66 + i / 60) for i in range(3)]
        left[0][metric], left[1][metric], right[1][metric] = 99, 25, 30
        pairs = match_routes(left, right, 8.34)
        rows, _ = compare(pairs, 3)
        section, = scene_seconds(pairs, rows, 66, 67)
        self.assertEqual(section["opaque_counters"], 3)
        self.assertEqual(section["n_" + metric], 1)
        self.assertEqual(section["baseline_" + metric], 25.)
        self.assertEqual(section["candidate_" + metric], 30.)

    def test_pair_on_scene_clock_without_reusing_or_reordering_frames(self):
        left = [sample(40, 110), sample(41, 110.006), sample(42, 111)]
        right = [sample(5, 110.005), sample(6, 111.009)]
        pairs = match_routes(left, right, 8.34)
        self.assertEqual([(a["frame"], b["frame"]) for a, b in pairs], [(41, 5)])
        with self.assertRaises(ValueError):
            match_routes(left, right[::-1], 8.34)
        with self.assertRaises(ValueError):
            match_routes(left, right, float("nan"))

    def test_frequency_filter_uses_joint_range_and_cannot_rematch(self):
        # The nearest frame differs in frequency. A more distant match is not eligible.
        left = [sample(1, 110), sample(2, 111)]
        right = [sample(6, 110.001, 710), sample(7, 110.007), sample(8, 111, 768)]
        pairs = match_routes(left, right, 8.34)
        rows, report = compare(pairs, 3)
        self.assertEqual(len(rows), 2)
        self.assertEqual(rows[0]["candidate_frame"], 6)
        self.assertEqual(report["matched"]["frames"], 2)
        self.assertEqual(report["same_frequency"]["frames"], 0)
        self.assertEqual(report["same_frequency"]["metrics"], {})
        self.assertEqual(report["lower_frequency"]["frames"], 1)
        self.assertEqual(report["unclassified"]["frames"], 1)

    def test_frequency_class_requires_two_stable_nonoverlapping_ranges(self):
        baseline = [sample(i, i) for i in range(4)]
        candidate = [sample(i, i, 815) for i in range(4)]
        candidate[1].update(command_min_mhz=805)
        candidate[2].update(command_min_mhz=0)
        candidate[3].update(samples=0)
        records, report = compare(list(zip(baseline, candidate)), 3)
        self.assertEqual(records[0]["frequency_group"], "higher_frequency")
        self.assertEqual(report["higher_frequency"]["frames"], 1)
        self.assertEqual(report["unclassified"]["frames"], 3)

    def test_clock_and_opaque_coverage_are_separate(self):
        left = [sample(i, i) for i in range(1, 5)]
        right = [sample(i, i, duration=3) for i in range(1, 5)]
        right[0].update(samples=1)
        right[1].update(command_max_mhz=790.)
        right[2].update(opaque_switch_ms=.8)
        right[2].pop(FREQ)
        rows, report = compare(match_routes(left, right, 8.34), 3)
        self.assertEqual([r["same_frequency"] for r in rows], [0, 0, 1, 1])
        self.assertEqual(report["opaque_counters"]["frames"], 1)
        self.assertEqual(report["same_frequency"]["metrics"]["opaque_net_ms"]["median_delta"], -1.)
        self.assertEqual(report["same_frequency"]["metrics"]["opaque_net_ms"]["decreases"], 2)
        with self.assertRaises(ValueError):
            compare([], 3)

    def test_require_hardware_records_and_one_pass_through_window(self):
        with tempfile.TemporaryDirectory() as name:
            folder = Path(name)
            info = folder / "route_info.json"
            info.write_text(json.dumps({"kind": "timing", "frames": 2}))
            with (folder / "route_frames.csv").open("w", newline="") as stream:
                out = csv.DictWriter(stream, fieldnames=sample(1, 1))
                out.writeheader()
                out.writerows([sample(1, 110), dict(sample(2, 111), elapsed=231)])
            with self.assertRaisesRegex(ValueError, "counters"):
                load_route(folder, 109, 120)
            info.write_text(json.dumps({"kind": "counters", "frames": 2}))
            with self.assertRaisesRegex(ValueError, "lap"):
                load_route(folder, 109, 120)
            selected = load_route(folder, 109, 111)
            self.assertEqual([row["frame"] for row in selected], [1])
            self.assertAlmostEqual(selected[0]["other_residual_ms"], 8.2)
            with (folder / "route_frames.csv").open("w", newline="") as stream:
                out = csv.DictWriter(stream, fieldnames=sample(1, 1))
                out.writeheader()
                out.writerows([sample(1, 110), dict(sample(2, 111), vs="other")])
            with self.assertRaisesRegex(ValueError, "single identified"):
                load_route(folder, 109, 120)
