"""Hardware-free checks for the optional Android Snapdragon Profiler run."""
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

import gpu_layers
import report_gpu_layers
import sdpcli


class CounterTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        (self.root / "metrics.txt").write_text(
            "GPU:\n===\n  89.\tLRZ Pixels Killed\n  3.\t% LRZ Busy\n"
            "  12.\tLRZ Prims Killed\nCPU:\n  78.\tCPU Frequency\n")
        (self.root / "capture.json").write_text(json.dumps({
            "version": "test", "pose": 0, "period_ms": 100, "count": 3, "groups": ["geometry"]}))
        self.group = self.root / "geometry"
        self.group.mkdir()
        self.csv = self.group / "results.csv"
        self.csv.write_text("% LRZ Busy,LRZ Pixels Killed,LRZ Prims Killed,\n"
                            "100,999,5,\n40,30,0,\n50,90,0,\n")
        self.log = self.group / "profiler.log"
        self.log.write_text("GGPM: Metric 3: '% LRZ Busy' not defined correctly\n")

    def read(self):
        return sdpcli.summarize(self.root, gpu_layers.distribution)

    def test_gpu_only_and_header_mapping(self):
        data = self.read()
        metrics = data["metrics"]
        self.assertEqual(len(metrics), 3)
        self.assertEqual(metrics["LRZ Pixels Killed"]["id"], 89)
        self.assertEqual(metrics["LRZ Pixels Killed"]["p50"], 60)
        self.assertEqual(metrics["% LRZ Busy"]["p95"], 50)
        self.assertEqual(metrics["% LRZ Busy"]["status"], "definition_warning")
        self.assertEqual(metrics["LRZ Prims Killed"]["status"], "zero_only")
        self.assertEqual(data["nonzero"], 2)

    def test_unavailable_does_not_become_zero(self):
        self.log.write_text("GGPMCollector: GPU metric 'LRZ Prims Killed' (KEY) cannot be monitored\n")
        metric = self.read()["metrics"]["LRZ Prims Killed"]
        self.assertEqual(metric["status"], "unavailable")
        self.assertNotIn("p50", metric)

    def test_bad_samples_and_partial_capture(self):
        original = self.csv.read_text()
        for value in ["nan", "inf", "-1", "120", "n/a"]:
            self.csv.write_text(original.replace("40,", value + ","))
            m = self.read()["metrics"]["% LRZ Busy"]
            self.assertEqual((m["rejected"], m["n"], m["p50"]), (1, 1, 50))
            self.csv.write_text(original.replace("40,", value + ",").replace("50,", "nan,"))
            self.assertEqual(self.read()["metrics"]["% LRZ Busy"]["status"], "invalid")
        for bad in [original[:-10], original.replace("LRZ Prims", "Other"),
                    original.replace("40,30", "40"), original.replace("LRZ Prims", "LRZ Pixels")]:
            self.csv.write_text(bad)
            with self.assertRaises(ValueError):
                self.read()

    def test_recompute_keeps_clean_timing(self):
        frame = self.root / "timing.log"
        frame.write_text("frame_id=1 gpu_span_ms=13\n")
        report = gpu_layers.analyze(None, frame, None, frame, None, 0, 1, self.root)
        self.assertEqual(report["L4"]["gpu_ms"]["p95"], 13)
        self.assertEqual(report["L3"]["sdpcli"]["nonzero"], 2)
        html = report_gpu_layers.render([report])
        self.assertIn("LRZ Pixels Killed", html)
        self.assertIn("全设备", html)
        self.assertIn("全零", html)
        (self.root / "frame.log").write_text(frame.read_text())
        with self.assertRaisesRegex(ValueError, "L4"):
            gpu_layers.analyze(None, frame, None, self.root / "frame.log", None, 0, 1, self.root)
        (self.root / "log.txt").write_text("fixed_time=117.0")
        with self.assertRaisesRegex(ValueError, "pose"):
            gpu_layers.analyze(None, frame, None, frame, None, 0, 1, self.root)

    @patch("sdpcli.subprocess.run")
    def test_capture_android_crlf_and_cleanup(self, run):
        device = Mock(adb=["adb"])
        device.shell.side_effect = ["", "version", "GPU:\n 5. LRZ Pixels Killed",
                                    "444\r\r\nrunning", "GGPMCollector: ready", ""]
        sdpcli.capture(device, self.root, self.root, 0, iter([100, 310]).__next__)
        self.assertIn("--pid=444 ", device.shell.call_args_list[4].args[0])
        self.assertIn("pull", run.call_args.args[0])
        self.assertIn("rm -rf /data/local/tmp/opticks-sdp-", device.shell.call_args.args[0])
        device.shell.side_effect = ["", "version", "GPU:\n 5. LRZ Pixels Killed",
                                    "444\r\nrunning", ""]
        with self.assertRaisesRegex(RuntimeError, "No new frames"):
            sdpcli.capture(device, self.root, self.root, 0, lambda: 300)
        self.assertIn("rm -rf /data/local/tmp/opticks-sdp-", device.shell.call_args.args[0])

    def test_duplicate_id_and_missing_gpu(self):
        for text in ["CPU:\n1. Name", "GPU:\n1. A\n1. B", "GPU:\n1. A\n2. A"]:
            with self.assertRaises(ValueError):
                sdpcli.catalog(text)


if __name__ == "__main__":
    unittest.main()
