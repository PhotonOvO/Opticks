import tempfile
import unittest
from pathlib import Path

from capture_gpu_layers import Device
from route_pressure import annotate_command, annotate_opaque, annotate_tile, independent, scene_rows


class RoutePressureTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.file = self.folder / "frame.log"
        self.base = ("pipeline_statistics=1 period=0\n"
                     "route_clock 42 110.25\npass_gpu\t42\tTileDeferred\t9.0\n"
                     "frame_id=42 gpu_span_ms=13.9\n"
                     "present_id=41 actual_ns=10000000\npresent_id=42 actual_ns=26700000\n")

    def test_offset_and_fixed_pose_are_exclusive(self):
        for bad in (120, -1, 1.5, False):
            with self.assertRaises(ValueError):
                Device("serial", route_start=bad)
        with self.assertRaisesRegex(ValueError, "moving camera"):
            Device("serial", route_start=0).run(self.folder, "timing", 1, 500, 1)

    def test_timing_and_workload_remain_separate(self):
        self.file.write_text(self.base)
        rows, report = independent(self.folder, 1, 41)
        self.assertEqual(report["kind"], "timing")
        self.assertEqual(rows[0]["present_ms"], 16.7)
        self.assertEqual(rows[0]["second"], 110)
        workload = self.base.replace("period=0", "period=1")
        self.file.write_text(workload)
        with self.assertRaisesRegex(ValueError, "Incomplete"):
            independent(self.folder, 1, 41)
        self.file.write_text(workload + "workload=42 scope=OpaqueMDI ia_vertices=30 ia_primitives=10 "
                             "vs=12 clip_in=10 clip_out=8 fs=100 cs=0\n")
        rows, report = independent(self.folder, 1, 41)
        self.assertEqual(report["kind"], "workload")
        self.assertEqual(rows[0]["vs"], 12)
        (self.folder / "qp.csv").touch()
        with self.assertRaisesRegex(ValueError, "Instrumented"):
            independent(self.folder, 1, 41)

    def test_never_backfill_missing_or_nonmonotonic_clocks(self):
        for stamp in ("110.25", "109", "nan", "inf"):
            with self.assertRaises(ValueError):
                scene_rows(self.base + f"route_clock 43 {stamp}\npass_gpu\t43\tTileDeferred\t2\n", [42, 43])
        with self.assertRaises(ValueError):
            scene_rows(self.base, [42, 43])
        with self.assertRaises(ValueError):
            scene_rows(self.base + "route_clock 42 110.26\n", [42])

    def test_whole_command_frequency_does_not_replace_opaque_samples(self):
        row = dict(frame=31, command_mhz=730, opaque_mhz=765, spread_mhz=0)
        samples = [{"GPU Average Frequency": value} for value in (645., 730., 765.)]
        annotate_command(row, samples)
        self.assertEqual(row["command_min_mhz"], 645.)
        self.assertEqual(row["command_max_mhz"], 765.)
        self.assertEqual(row["command_spread_mhz"], 120.)
        self.assertEqual(row["spread_mhz"], 0)
        self.assertEqual(row["opaque_mhz"], 765)
        empty = {"command_mhz": None}
        annotate_command(empty, [])
        self.assertNotIn("command_spread_mhz", empty)
        annotate_command(empty, [{"GPU Average Frequency": 0.}])
        self.assertEqual(empty["command_min_mhz"], 0.)
        with self.assertRaises(ValueError):
            annotate_command(row, [{"GPU Average Frequency": float("nan")}])

    def test_opaque_fragment_peak_retains_the_median_and_skips_other_intervals(self):
        key = "Fragments Shaded / Second"
        samples = [{"GPU Average Frequency": 765, "opaque": 1, key: v} for v in (120e6, 130e6, 1.8e9)]
        samples.append({"GPU Average Frequency": 760, "opaque": 0, key: 3e9})
        row = dict(opaque_switch_ms=0)
        annotate_opaque(row, samples)
        self.assertEqual(row[key], 130e6)
        self.assertEqual(row["opaque_peak_fragments_per_second"], 1.8e9)
        self.assertEqual(row["spread_mhz"], 0)
        switched = dict(opaque_switch_ms=.1)
        annotate_opaque(switched, samples)
        self.assertNotIn("opaque_peak_fragments_per_second", switched)
        annotate_opaque(switched, [])
        limited = dict(opaque_switch_ms=0)
        annotate_opaque(limited, [{"GPU Average Frequency": 765, "opaque": 1}])
        self.assertNotIn("opaque_peak_fragments_per_second", limited)

    def test_render_pass_tail_overlap_stays_in_the_main_pass(self):
        # Thirteen adjacent intervals. Only the final one contains a switch.
        edges = tuple(i * 1_000_000 for i in range(14))

        def off(start, stop):
            return max(0, min(stop, 12_950_000) - max(start, 12_050_000))

        row = dict(opaque_ms=1., opaque_net_ms=1., opaque_switch_ms=0.)
        annotate_tile(row, edges, off)
        self.assertEqual(row["tail_switch_ms"], .9)
        self.assertAlmostEqual(row["tail_net_ms"], .1)
        self.assertEqual(row["tail_ms"], 1.)
        self.assertAlmostEqual(row["tile_net_ms"], 12.1)
        self.assertEqual(row["tile_switch_ms"], .9)
        self.assertEqual(row["lighting_switch_ms"], 0.)
        row["opaque_net_ms"] = .7
        with self.assertRaisesRegex(ValueError, "Opaque"):
            annotate_tile(row, edges, off)
