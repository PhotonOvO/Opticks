import contextlib
import csv
import io
import tempfile
import unittest
from pathlib import Path

from tools.hmobile_report import report


class SustainedReportTest(unittest.TestCase):
    def run_sample(self, strict=True, slow=False, **changes):
        row = dict(present_s=0, record_ms=1, gpu_span_ms=12, footprint_mib=970,
                   thermal=0, dropped_total=0, probe_budget=32, multi_bounce=1,
                   production_lighting=1, meshlets=0, compact_scene=1, opaque_hiz=0,
                   skinned_actor=1, tile=1, metalfx=1, dynamic=0, motion_node=-1,
                   tlas_builds=0, tlas_refits=0, rt_instance_bytes=0, probe_trace=1,
                   metalfx_written=1, render_width=1280, render_height=720,
                   display_width=1920, display_height=1080, profile_serial=1, tile_gpu_ms=5)
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "sample.csv"
            with path.open("w", newline="") as stream:
                writer = csv.DictWriter(stream, fieldnames=row)
                writer.writeheader()
                for i in range(1801):
                    delay = min(max(i-600, 0), 600) * (1/59 - 1/60) if slow else 0
                    row.update(present_s=i/60 + delay, profile_serial=i+1, tlas_builds=int(i == 0))
                    writer.writerow({**row, **changes} if i == 900 else row)
            with contextlib.redirect_stdout(io.StringIO()) as output:
                result = report(path, short=True, input_720p=True, sustained=strict)
            return result, output.getvalue().splitlines()[-1]

    def test_baseline(self):
        self.assertEqual(self.run_sample()[0], 0)
        self.assertEqual(self.run_sample(strict=False, footprint_mib=1024)[0], 0)

    def test_transient_regressions(self):
        for field, value, failure in [('footprint_mib', 1024, 'runtime_memory'),
                                      ('skinned_actor', 0, 'actor'), ('slow', True, 'rolling'),
                                      ('dropped_total', 1, 'presentation'),
                                      ('multi_bounce', 0, 'probes'), ('meshlets', 1, 'geometry'),
                                      ('production_lighting', 0, 'lighting')]:
            with self.subTest(field=field):
                self.assertEqual(self.run_sample(**{field: value}), (1, 'FAIL: ' + failure))
