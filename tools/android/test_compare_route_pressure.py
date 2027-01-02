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
    def test_p95_budget_replaces_whole_pairs_and_splits_rank_interactions(self):
        # With two pairs P95 is the max. Replacing the fast group first
        # leaves the max unchanged. Replacing it last raises it by 4 ms.
        a = [sample(1, 1., duration=8), sample(2, 2., duration=1)]
        b = [sample(1, 1., duration=2), sample(2, 2., mhz=660, duration=6)]
        rows, report = compare(list(zip(a, b)), 3)
        budget = report["tail"]
        self.assertEqual((budget["baseline_p95_ms"], budget["candidate_p95_ms"]), (17, 15))
        self.assertEqual(budget["delta_p95_ms"], -2)
        self.assertEqual(budget["delta_p99_ms"], -2)
        self.assertEqual([r["baseline_tail"] for r in rows], [1, 0])
        self.assertEqual([r["candidate_tail"] for r in rows], [0, 1])
        groups = {r["frequency_group"]: r for r in budget["groups"]}
        self.assertEqual(groups["same_frequency"]["p95_contribution_ms"], -4)
        self.assertEqual(groups["lower_frequency"]["p95_contribution_ms"], 2)
        self.assertEqual(groups["same_frequency"]["left_tail"], 1)
        self.assertEqual(groups["lower_frequency"]["entered_tail"], 1)
        self.assertEqual(groups["unclassified"]["frames"], 0)
        self.assertNotIn("baseline_p95_ms", groups["unclassified"])

    def test_tail_uses_nearest_rank_including_ties_and_unclassified_pairs(self):
        a = [sample(i, i, duration=i) for i in range(1, 21)]
        b = [dict(row) for row in a]
        b[-1]["samples"] = 0
        b[-1]["gpu_ms"] = 10.
        b[0]["gpu_ms"] = 27.
        rows, report = compare(list(zip(a, b)), 3)
        tail = report["tail"]
        self.assertEqual((tail["baseline_p95_ms"], tail["candidate_p95_ms"]), (28, 27))
        self.assertEqual(sum(x["baseline_tail"] for x in rows), 2)
        self.assertEqual(sum(x["candidate_tail"] for x in rows), 3)
        self.assertEqual(sum(r["frames"] for r in tail["groups"]), 20)
        self.assertAlmostEqual(sum(r["p95_contribution_ms"] for r in tail["groups"]), -1.)
        self.assertAlmostEqual(sum(r["p99_contribution_ms"] for r in tail["groups"]), -1.)
        self.assertEqual(next(g for g in tail["groups"] if g["frequency_group"] == "unclassified")["left_tail"], 1)

    def test_tail_budget_zero_for_unchanged_timings_at_mixed_clocks(self):
        a = [sample(i, i, duration=i / 10) for i in range(130)]
        b = [sample(i, i, mhz=(765, 600, 820)[i % 3], duration=i / 10) for i in range(130)]
        rows, report = compare(list(zip(a, b)), 3)
        for group in report["tail"]["groups"]:
            self.assertEqual(group["entered_tail"] + group["left_tail"], 0)
            self.assertEqual(group["p95_contribution_ms"], 0)
            self.assertEqual(group["p99_contribution_ms"], 0)
        self.assertEqual(sum(x["baseline_tail"] for x in rows), 7)
        self.assertEqual(len(rows), 130)

    def test_tail_accepts_single_pass_iterators_and_rejects_invalid_times(self):
        rows, report = compare(iter([(sample(1, 1), sample(2, 1, duration=3))]), 3)
        self.assertEqual(report["tail"]["delta_p95_ms"], -1)
        self.assertEqual(rows[0]["candidate_gpu_ms"], 12)
        for duration in (-1, float("inf"), float("nan")):
            with self.assertRaisesRegex(ValueError, "GPU frame time"):
                compare([(sample(1, 1), dict(sample(2, 1), gpu_ms=duration))], 3)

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
