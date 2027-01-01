"""Regression cases for the Android GPU analysis pipeline."""
import tempfile
import unittest

import report_gpu_layers
from pathlib import Path

from gpu_layers import analyze, compile_stats, distribution, frame_stats, trace_stats


class LayersTests(unittest.TestCase):
    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.root = Path(root.name)

    def file(self, name, text):
        p = self.root / name
        p.write_text(text, encoding="utf-8")
        return p

    def test_nearest_rank_and_empty(self):
        result = distribution(range(1, 101))
        self.assertEqual((result["p50"], result["p95"], result["p99"]), (50.5, 95, 99))
        self.assertEqual(distribution([]), {"n": 0})

    def test_no_bridge_across_missing_presents(self):
        log = self.file("frame.log", """frame_id=1 gpu_span_ms=80
frame_id=2 gpu_span_ms=9
frame_id=3 gpu_span_ms=17
frame_id=4 gpu_span_ms=13
present_id=1 actual_ns=1000000
present_id=2 actual_ns=17000000
present_id=4 actual_ns=50000000
pass_gpu\t3\tTileDeferred\t14.0
""")
        l2, l4 = frame_stats(log, 1, 3)
        self.assertFalse(l2["enabled"])
        self.assertEqual(l4["present_ms"]["n"], 1)
        self.assertEqual(l4["missing_intervals"], 2)
        self.assertEqual(l4["gpu_over_budget"], 1)
        self.assertEqual(l4["pass_at_slow_frames_ms"]["TileDeferred"]["p50"], 14.0)

    def test_reject_incomplete_and_duplicate_gpu_frames(self):
        with self.assertRaisesRegex(ValueError, "Missing"):
            frame_stats(self.file("x", "frame_id=2 gpu_span_ms=1"), 1, 2)
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            frame_stats(self.file("x", "frame_id=2 gpu_span_ms=1\n"*2), 1, 1)

    def test_l2_availability_and_clean_timing(self):
        diag = self.file("detail", """pipeline_statistics=1 period=2
frame_id=1 gpu_span_ms=99
workload=1 scope=OpaqueMDI ia_vertices=9 ia_primitives=3 vs=7 clip_in=3 clip_out=2 fs=4 cs=0
frame_id=2 gpu_span_ms=98
frame_id=3 gpu_span_ms=97
workload_unavailable=3
""")
        clean = self.file("clean", "".join(f"frame_id={i} gpu_span_ms=11\n" for i in range(1, 4)))
        probe = self.file("probe", '{"status":"permission_denied","errno":1}')
        report = analyze(None, diag, None, clean, probe, 0, 3)
        self.assertEqual(report["L2"]["expected"], 2)
        self.assertEqual(report["L2"]["read_errors"], 1)
        self.assertEqual(report["L2"]["scopes"]["OpaqueMDI"]["fs"]["mean"], 4)
        self.assertEqual(report["L3"]["kgsl"]["status"], "permission_denied")
        self.assertEqual(report["L4"]["gpu_ms"]["p95"], 11)
        html = report_gpu_layers.render([report])
        self.assertIn("permission_denied", html)
        self.assertIn("OpaqueMDI", html)
        self.assertNotIn("99.000", html)

    def test_shader_match_with_reordered_timestamps_and_partial_tail(self):
        digest = "a"*64
        self.file("p7-e1-2.txt", f"Native code with blake3 {digest}:\n")
        index = self.file("index.tsv", """module\t2\t100\tgbuffer
stage\t7\t1\t16\t2\tfragmentOpaqueMain
exe\tp7-e1\t7\t1\t16\t128\tFS\tfragment
stat\tp7-e1\tRegisters used\t2\t8
ir\tp7-e1\t2\tIR3 Assembly\t1\t125\tp7-e1-2.txt
""")
        exe = compile_stats(index)["executables"]
        self.assertEqual(exe["p7-e1"]["stats"]["Registers used"], 8)
        frame = f"""1 +0: start_cmd_buffer
2 +1: start_render_pass attachment_count=6, width=1280, height=720
3 +1: start_draw_ib_sysmem
6000000 +5999997: end_draw_ib_sysmem
4 -5999996: start_draw fs_sha1={digest}
5000004 +5000000: end_draw
6000100 +1000096: end_render_pass tiledRender=false, drawCount=1, lrzDisableReason=changed, lrzDisabledAtDraw=1, lrzStatus=DISABLED
"""
        trace = self.file("trace", "1 +0: start_cmd_buffer\n2 +1: end_cmd_buffer\n"
                          + (frame+"7000000 +1: end_cmd_buffer\n")*2 + frame)
        summary = trace_stats(trace, exe, 1, 2)
        self.assertEqual(summary["shader_matches"]["fragmentOpaqueMain"], ["p7-e1"])
        self.assertEqual(summary["event_ms"]["fragmentOpaqueMain"]["mean"], 5)
        self.assertEqual(summary["modes"], {"SYSMEM": 1})
        self.assertEqual(summary["draw_orders"], {"fragmentOpaqueMain": 1})
        self.assertEqual(summary["lrz_disabled_at_draw"], {"1": 1})
        self.assertEqual(summary["lrz_status"], {"DISABLED": 1})
        self.assertEqual(summary["missing"], 1)


if __name__ == "__main__":
    unittest.main()
