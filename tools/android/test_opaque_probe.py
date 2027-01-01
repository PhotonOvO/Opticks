import tempfile
import unittest
from pathlib import Path

from opaque_probe import analyze_switches, extract, geometry_stats


def sample(end, off=0, on=0, draw=1_000_000, ib=1_001_000):
    # CP clock uses 19.2 ticks per microsecond. The IB appears first in log order.
    return (f"{draw-1000} +1: start_render_pass attachment_count=6, width=1280\n"
            f"{ib} +2: end_draw_ib_sysmem \n"
            f"{draw-500} +1: start_draw count=1\n"
            + "".join(f"{draw-k} -1: end_draw \n" for k in (3, 2, 1, 0))
            + f"{end} +1: end_render_pass tiledRender=false, p0Away={off}, "
              f"p0Back={on}, p0Now={end*192//10000}, lrzStatus=DISABLED\n")


class ProbeTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "trace.txt"

    def test_late_and_duplicate_switch(self):
        trace = sample(2_000_000) + sample(4_001_000, 21120, 36480, 4_000_000, 4_000_300)
        self.path.write_text(trace + sample(6_002_000, 21120, 36480, 6_000_000, 6_000_100))
        result = analyze_switches(self.path, 0, 2)
        self.assertEqual(result["pairs_in_trace"], 1)
        self.assertEqual(result["long_with_switch"], 1)
        self.assertEqual(result["short_with_switch"], 0)
        self.assertAlmostEqual(result["long_overlap_ms"]["p50"], .8)
        self.assertAlmostEqual(result["long_unmatched_ms"]["p50"], .2)
        self.assertAlmostEqual(result["after_ib_ms"]["p95"], .999)

    def test_clipped_overlap_and_clock_reset(self):
        self.path.write_text(sample(2_000_000, 9600, 28800) +
                             sample(4_000_000, 66000, 64000, 3_000_000, 3_001_000))
        result = analyze_switches(self.path, 0, 2)
        self.assertEqual(result["pairs_in_trace"], 1)
        self.assertEqual(result["opaque_with_switch"], 1)
        self.assertAlmostEqual(result["long_overlap_ms"]["p95"], .5)

    def test_no_fake_confirmation(self):
        self.path.write_text(sample(2_000_000))
        result = analyze_switches(self.path, 0, 1)
        self.assertEqual(result["long_with_switch"], 0)
        self.assertEqual(result["pairs_in_trace"], 0)
        self.assertAlmostEqual(result["long_unmatched_ms"]["p50"], 1.)

    def test_geometry_sweep(self):
        tags = [1, 2, 3, 4, 5, 6, 7, 8, 8, 7, 6, 5, 4, 3, 2, 1, 0, 0]
        self.path.write_text("".join(f"geometry_probe {frame} {slot}\n"
                                     for frame, slot in enumerate(tags, 1)))
        groups = geometry_stats(self.path, 0, tags, [v / 2 for v in tags])
        self.assertEqual(groups[8]["gross_ms"]["n"], 2)
        self.assertEqual(groups[14]["gross_ms"]["p50"], 4)
        self.assertEqual(groups[15]["unmatched_ms"]["p50"], 2.5)
        self.assertEqual(groups[18]["gross_ms"]["p50"], 8)
        with self.assertRaisesRegex(ValueError, "Missing geometry"):
            geometry_stats(self.path, 1, tags, tags)
        with self.assertRaisesRegex(ValueError, "Not enough"):
            geometry_stats(self.path, 0, [1], [1])
        self.path.write_text("geometry_probe 1 2\n")
        with self.assertRaisesRegex(ValueError, "Out-of-order"):
            geometry_stats(self.path, 0, tags, tags)
        self.path.write_text("geometry_probe 1 1\ngeometry_probe 1 1\n")
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            geometry_stats(self.path, 0, tags, tags)

    def test_invalid_input(self):
        self.path.write_text(sample(2_000_000).replace("p0Now=38400", "p0Now=0"))
        with self.assertRaisesRegex(ValueError, "clock"):
            analyze_switches(self.path, 0, 1)
        self.path.write_text(sample(2_000_000, ib=2_000_001))
        with self.assertRaisesRegex(ValueError, "Unordered"):
            analyze_switches(self.path, 0, 1)
        self.path.write_text(sample(2_000_000).replace("tiledRender=false", "tiledRender=true"))
        with self.assertRaisesRegex(ValueError, "SYSMEM"):
            analyze_switches(self.path, 0, 1)
        self.assertEqual(extract(self.path)[0], [None])
