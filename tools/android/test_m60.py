import math
import tempfile
from bake_camera import bake
import unittest
from pathlib import Path

from m60 import correlate, frame_metrics, score
from report_m60 import audit


class CameraTests(unittest.TestCase):
    def test_bistro_loop(self):
        for name in ("Bistro.camera", "BistroML.camera"):
            with self.subTest(track=name):
                self.check_track(name)

    def test_ml_opening_frames_the_dancer(self):
        track = list(bake(Path(__file__).with_name("BistroML.camera")))
        center = (-21, 1.15, 8.5)
        for x, y, z, yaw, pitch in track[:8*60]:
            dx, dy, dz = center[0]-x, center[1]-y, center[2]-z
            target_yaw = math.degrees(math.atan2(dz, dx))
            target_pitch = math.degrees(math.atan2(dy, math.hypot(dx, dz)))
            self.assertLess(abs(math.remainder(target_yaw-yaw, 360)), 20)
            self.assertLess(abs(target_pitch-pitch), 10)
            self.assertGreater(math.hypot(dx, dz), 2.5)

    def check_track(self, name):
        track = list(bake(Path(__file__).with_name(name)))
        self.assertEqual(len(track), 7200)
        speeds = []
        for a, b in zip(track, track[1:] + track[:1]):
            speeds.append(math.dist(a[:3], b[:3]) * 60)
            self.assertLess(abs(math.remainder(b[3] - a[3], 360)) * 60, 40)
            self.assertLess(abs(b[4] - a[4]) * 60, 40)
        self.assertGreater(min(speeds), 0)
        self.assertLess(max(speeds) / min(speeds), 1.01)


class CadenceTests(unittest.TestCase):
    def test_120hz_requires_half_rate(self):
        period = 8_333_333
        self.assertTrue(score(list(range(0, 1201 * 10**9, 2 * period)), period)["cadence_pass"])
        self.assertFalse(score(list(range(0, 1201 * 10**9, period)), period)["cadence_pass"])

    def test_missing_or_duplicate_frames(self):
        period = 16_666_667
        series = list(range(0, 1201 * 10**9, period))
        with self.assertRaises(ValueError):
            score(series[:500], period)
        with self.assertRaises(ValueError):
            score([0] + series, period)
        del series[36000:36005]
        self.assertFalse(score(series, period)["cadence_pass"])

    def test_frame_correlation(self):
        log = "present_id=8 actual_ns=1000\npresent_id=9 actual_ns=1101"
        self.assertTrue(correlate([1000, 1100], log, 100)["complete"])
        self.assertFalse(correlate([1000, 1100], log.replace("id=9", "id=10"), 100)["complete"])
        self.assertFalse(correlate([1000, 1200], log, 100)["complete"])

    def test_metrics_join_by_id_and_do_not_fill_missing_times(self):
        log = ("present_id=5 actual_ns=1000\npresent_id=6 actual_ns=1100\n"
               "serial=5 frame_id=4 cpu_record_ms=1.25\n"
               "frame_id=4 gpu_span_ms=8.35\nframe_id=6 gpu_span_ms=100.0\n")
        with tempfile.TemporaryDirectory() as folder:
            metrics = frame_metrics(Path(folder), [1000, 1101], log, 100)
            self.assertEqual(metrics["cpu_record_ms"]["count"], 1)
            self.assertEqual(metrics["gpu_span_ms"]["p99"], 8.35)

    def test_device_audit_rejects_missing_ids(self):
        period = 16_666_667
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            times = [(i + 1) * period for i in range(3601)]
            (root / "present.csv").write_text("actual_present_ns\n" + "\n".join(map(str, times)))
            lines = [f"present_id={i + 1} actual_ns={t}" for i, t in enumerate(times)]
            (root / "renderer.log").write_text("\n".join(lines))
            counters = [f"serial={i} frame_id={i} cpu_record_ms=1.2" for i in range(1, 601) if i != 400]
            counters += ["phase_frame=18 pass=TileDeferred surface_ms=13 lighting_ms=0 repeats=2",
                         "phase_frame=19 pass=TileDeferred surface_ms=9 lighting_ms=1 repeats=1",
                         "fragment_frame=18 surface=150 lighting=200",
                         "fragment_frame=19 surface=150 lighting=100"]
            counters += ["phase_frame=17 pass=TileDeferred surface_ms=7.25 lighting_ms=2.75",
                         "phase_frame=400 pass=TileDeferred surface_ms=999 lighting_ms=999",
                         "fragment_frame=17 surface=150 lighting=100",
                         "fragment_frame=77 surface=1 lighting=0"]
            counters += ["csm rendered=4 requested=600 end=300", "csm rendered=7 requested=600 end=600",
                         "profile=297 cull total=12 visible=9 frustum=2 occlusion=1 lod=2 saved_indices=90"]
            (root / "timings.log").write_text("\n".join(counters))
            (root / "thermal.txt").write_text("Thermal Status: 0\n  temperature: 257\n")
            (root / "installed.json").write_text("{}")
            result = audit(root, 60, period, root / "report")
            self.assertEqual(result["frames"], len(times))
            self.assertEqual(result["battery_celsius"], [25.7])
            self.assertEqual(result["surface_coverage"], 1.0)
            self.assertEqual(result["tile_boundary_ms"]["Paired total"]["p50"], 10.0)
            self.assertEqual(result["tile_estimate_ms"]["Lighting marginal"]["p50"], 3.0)
            self.assertEqual(result["fragment_invocations"]["ratio"]["p50"], 1.5)
            self.assertEqual(result["csm_samples"], {"rendered": 4, "requested": 600})
            self.assertIn("297,12,9,2,1,2,90", (root / "report/culling.csv").read_text())
            del lines[10]
            (root / "renderer.log").write_text("\n".join(lines))
            with self.assertRaisesRegex(ValueError, "gap"):
                audit(root, 60, period, root / "incomplete")

    def test_short_run_never_qualifies(self):
        period = 16_666_667
        self.assertFalse(score(list(range(0, 61 * 10**9, period)), period, 60)["cadence_pass"])


if __name__ == "__main__":
    unittest.main()
