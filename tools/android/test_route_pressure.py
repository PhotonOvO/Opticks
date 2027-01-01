import tempfile
import unittest
from pathlib import Path

from capture_gpu_layers import Device
from route_pressure import independent, scene_rows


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
