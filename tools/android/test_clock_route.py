import tempfile
import unittest
from pathlib import Path

from capture_qp import ClockCapture, capture
from clock_route import ClockReads, analyze
from qp_timeline import FREQ
from route_pressure import independent


class ClockRouteTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.log = self.folder / "frame.log"
        self.base = ("pipeline_statistics=1 period=0\n"
                     "route_clock 42 110.25\npass_gpu\t42\tTileDeferred\t9.0\n"
                     "frame_id=42 gpu_span_ms=13.9\n"
                     "clock_submit 42 55 12000000\nclock_complete 42 55 28500000\n")
        self.log.write_text(self.base)
        self.data = [(i, i + 1000, {FREQ: 730}) for i in range(10_000_000, 34_000_000, 2_000_000)]
        self.qp = self.folder / "qp.csv"
        self.qp.write_text(f"before_ns,after_ns,{FREQ}\n" +
                           "".join(f"{a},{b},{v[FREQ]}\n" for a, b, v in self.data))

    def test_normal_queries_only(self):
        rows, info = analyze(self.folder, 1, 41)
        self.assertEqual(info["kind"], "clock")
        self.assertEqual(rows[0]["clock_status"], "stable")
        self.assertEqual(rows[0]["window_mean_mhz"], 730)
        self.assertEqual(rows[0]["window_ms"], 16.5)
        self.assertEqual(rows[0]["samples"], 10)
        self.qp.unlink()
        with self.assertRaisesRegex(ValueError, "Clock"):
            independent(self.folder, 1, 41)

    def test_both_uncertain_edges_and_baseline(self):
        self.data[0][2][FREQ] = 1
        for i in (1, 10):
            self.data[i][2][FREQ] = 610
            row = ClockReads(self.data).window(12_000_000, 28_500_000)
            self.assertEqual(row["clock_status"], "transition")
            self.assertEqual(row["samples"], 0)
            self.data[i][2][FREQ] = 730
        self.assertEqual(ClockReads(self.data).window(12_000_000, 28_500_000)["clock_status"], "stable")

    def test_median_bounds_do_not_claim_constant_clocks(self):
        self.data[2][2][FREQ] = 400
        reads = ClockReads(self.data)
        self.assertEqual(reads.window(11_000_000, 31_000_000)["clock_status"], "transition")
        self.assertEqual(reads.median_bounds(11_000_000, 31_000_000, 13)["median_status"], "bounded")
        self.assertEqual(reads.median_bounds(11_000_000, 31_000_000, 5)["median_status"], "short")
        for i in (3, 4, 5):
            self.data[i][2][FREQ] = 400
        result = ClockReads(self.data).median_bounds(11_000_000, 31_000_000, 13)
        self.assertEqual(result["median_status"], "ambiguous")
        self.assertEqual((result["median_min_mhz"], result["median_max_mhz"]), (400, 730))

    def test_uncovered_records_are_not_omitted_from_gpu_percentiles(self):
        extra = self.base.replace("42 ", "43 ").replace("42\t", "43\t").replace("55 ", "56 ")
        extra = extra.replace("110.25", "111.5").replace("12000000", "42000000").replace("28500000", "59000000")
        self.log.write_text(self.base + extra)
        rows, info = analyze(self.folder, 2, 41)
        self.assertEqual(rows[1]["median_status"], "outside")
        self.assertEqual(info["L4"]["gpu_ms"]["n"], 2)

    def test_gaps_outside_and_invalid_clocks(self):
        for start, end, expected in [(10_000_001, 25_000_000, "outside"), (20_000_000, 32_000_005, "outside"),
                                     (11_000_000, 31_000_000, "gap"), (1, 200_000_001, "wide")]:
            self.assertEqual(ClockReads(self.data[:4] + self.data[7:]).window(start, end)["clock_status"], expected)
        self.data[2][2][FREQ] = 0
        self.assertEqual(ClockReads(self.data).window(11_000_000, 21_000_000)["clock_status"], "invalid")

    def test_no_matching_by_order_alone(self):
        for bad in (self.base.replace("42 55 28", "42 66 28"), self.base + "clock_submit 42 55 222\n",
                    self.base.replace("28500000", "12500000"), self.base.replace("clock_complete", "absent")):
            self.log.write_text(bad)
            with self.assertRaises(ValueError):
                analyze(self.folder, 1, 41)

    def test_cannot_mix_with_heavy_probes(self):
        (self.folder / "trace.txt").touch()
        with self.assertRaisesRegex(ValueError, "trace"):
            analyze(self.folder, 1, 41)
        with self.assertRaisesRegex(ValueError, "Clock mode"):
            capture(ClockCapture("a", route_start=105), self.folder, None, None, -1, 2000, 100, clock_frames=120)
