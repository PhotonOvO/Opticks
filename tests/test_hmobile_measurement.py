import contextlib
import csv
import io
import tempfile
import unittest
from pathlib import Path

from tools.hmobile_prefix import screen
from tools.hmobile_timeline import timeline


class MeasurementTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.source = Path(tmp.name) / "source.csv"
        self.output = Path(tmp.name) / "times.csv"

    def write(self, frames, dropped=False):
        row = dict(record_ms=1, gpu_span_ms=12, footprint_mib=970, thermal=0,
                   probe_budget=32, multi_bounce=1, production_lighting=1, meshlets=0,
                   compact_scene=1, opaque_hiz=0, skinned_actor=1, tile=1, metalfx=1,
                   dynamic=0, motion_node=-1, tlas_refits=0, rt_instance_bytes=0,
                   probe_trace=1, metalfx_written=1, render_width=1280, render_height=720,
                   display_width=1920, display_height=1080, tile_gpu_ms=5, ddgi_gpu_ms=2)
        with self.source.open("w", newline="") as stream:
            for i in range(frames):
                row.update(present_s=i/60, profile_serial=max(i-1, 0),
                           tlas_builds=int(i == 0), dropped_total=int(dropped and i >= 3))
                if not i:
                    writer = csv.DictWriter(stream, row.keys())
                    writer.writeheader()
                writer.writerow(row)

    def test_prefix_duration_and_label(self):
        self.write(7201)
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(screen(self.source, 120), 0)
            with self.assertRaises(ValueError):
                screen(self.source, 600)
        self.assertIn("PREFIX PASS (120s only)", out.getvalue())

    def test_lag_and_observation_fallback(self):
        for dropped in (False, True):
            self.write(12, dropped)
            output = self.output.with_suffix(f".{dropped}.csv")
            with contextlib.redirect_stdout(io.StringIO()):
                timeline(self.source, output, frame_slots=2)
            with output.open() as stream:
                rows = list(csv.DictReader(stream))
            self.assertEqual(len(rows), 10)
            self.assertEqual(rows[0]["lag_frames"], "" if dropped else "2")
            self.assertEqual(float(rows[0]["seconds"]), 0.033333 if dropped else 0)
            self.assertEqual(float(rows[0]["observed_s"]), 0.033333)

    def test_first_gpu_sample_precedes_visible_frames(self):
        self.write(12)
        with contextlib.redirect_stdout(io.StringIO()):
            timeline(self.source, self.output)
        with self.output.open() as stream:
            first, second, *_ = csv.DictReader(stream)
        self.assertEqual(first["basis"], "observation")
        self.assertEqual(first["lag_frames"], "")
        self.assertEqual(second["lag_frames"], "3")
        self.assertEqual(float(second["seconds"]), 0)
        self.assertEqual(float(second["observed_s"]), .05)

    def test_explicit_submission_match_across_drop(self):
        self.write(12)
        with self.source.open() as stream:
            source = list(csv.DictReader(stream))
        with self.source.open("w", newline="") as stream:
            writer = csv.DictWriter(stream, [*source[0], "issued"])
            writer.writeheader()
            for i, row in enumerate(source):
                if i != 2:
                    writer.writerow(dict(row, issued=i+2, dropped_total=int(i > 2)))
        with contextlib.redirect_stdout(io.StringIO()):
            timeline(self.source, self.output)
        with self.output.open() as stream:
            by_serial = {r["serial"]: r for r in csv.DictReader(stream)}
        self.assertEqual(by_serial["2"]["basis"], "issued")
        self.assertEqual(by_serial["2"]["lag_frames"], "3")
        self.assertEqual(float(by_serial["2"]["seconds"]), 0)
        self.assertEqual(by_serial["4"]["basis"], "observation")
