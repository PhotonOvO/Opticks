"""Regression cases for the Android GPU analysis pipeline."""
import json
import tempfile
import unittest
from unittest.mock import patch

import capture_gpu_layers
import report_gpu_layers
from pathlib import Path

from gpu_layers import analyze, compile_stats, distribution, frame_stats, trace_stats


class LayersTests(unittest.TestCase):
    def test_spare_present_image(self):
        with self.assertRaises(ValueError):
            capture_gpu_layers.Device("test", spare_image=True)
        dev = capture_gpu_layers.Device("test", submit_phase_us=8100, spare_image=True)
        baseline = "present_buffers 2 0 3 3 4\n"
        spare = "present_buffers 2 6 3 4 5\n"
        read = capture_gpu_layers.present_buffers
        self.assertEqual(read(baseline, False)["actual"], 4)
        self.assertEqual(read(spare, dev.spare_image)["slots"], 3)
        self.assertEqual(read(spare * 2, True)["actual"], 5)
        for text in ("", baseline, baseline + spare, spare + "submit_phase 1\n" + spare, "present_buffers 2 3 3 4 4",
                     "present_buffers 4 0 3 4 4", "present_buffers 2 5 3 4 3"):
            with self.assertRaises(ValueError):
                read(text, True)

    def test_submit_phase_checks_actual_waits(self):
        text = ("submit_phase 120 120 8100 100 300 305\n"
                "submit_phase 121 121 8100 500 0 520\n"
                "submit_phase 122 122 8100 700 900 930\n")
        result = capture_gpu_layers.submit_phase_stats(text, 8100)
        self.assertEqual((result["frames"], result["slept"]), (2, 1))
        self.assertEqual(capture_gpu_layers.submit_phase_stats(text, 8100, end=122), result)
        for end in (121, 123):
            with self.assertRaises(ValueError):
                capture_gpu_layers.submit_phase_stats(text, 8100, end=end)
        for bad in ("", text * 2, text.replace("8100", "8200"), text.replace("930", "899"),
                    text.replace("700 900", "700 0")):
            with self.assertRaises(ValueError):
                capture_gpu_layers.submit_phase_stats(bad, 8100)

    def test_submit_phase_range(self):
        for value in (-1, 16667, True):
            with self.assertRaises(ValueError):
                capture_gpu_layers.Device("test", submit_phase_us=value)
        self.assertEqual(capture_gpu_layers.Device("test").submit_phase_us, 0)

    def test_isa_directory_from_current_process(self):
        for name in ("isa-2425", "isa-2425-Ab09zc"):
            log = f"I OpticksISA: mode=capture dir=/data/user/0/com.opticks.turnip/files/{name} active=1\n"
            self.assertEqual(capture_gpu_layers.capture_directory(log * 2, "2425"), f"files/{name}")

    def test_isa_directory_rejects_stale_or_inactive_captures(self):
        valid = "I OpticksISA: mode=capture dir=/data/user/0/com.opticks.turnip/files/isa-2425 active=1\n"
        for log in ("", valid.replace("2425", "24250"), valid.replace("active=1", "active=0"),
                    valid.replace("capture", "timing"), valid.replace("2425", "2425/../other"),
                    valid + valid.replace("2425", "2425-new123")):
            with self.subTest(log=log), self.assertRaises(RuntimeError):
                capture_gpu_layers.capture_directory(log, "2425")

    def test_playback_window_is_opt_in_and_uses_same_activity_for_both_modes(self):
        self.assertEqual(capture_gpu_layers.launch_command(None),
                         "am start -W -n com.opticks.turnip/android.app.NativeActivity")
        for mode, value in (("hidden", "true"), ("default", "false")):
            self.assertEqual(capture_gpu_layers.launch_command(mode),
                             "am start -W -n com.opticks.turnip/com.opticks.playback.PlaybackActivity "
                             "--ez opticks.immersive " + value)
        self.assertEqual(capture_gpu_layers.launch_command("scene"),
                         "am start -W -n com.opticks.turnip/com.opticks.playback.PlaybackActivity "
                         "--ez opticks.immersive true --ez opticks.surface true")
        with self.assertRaises(ValueError):
            capture_gpu_layers.launch_command("other")

    def test_scene_requires_the_actual_playback_surface(self):
        root = "com.opticks.turnip/com.opticks.playback.PlaybackActivity"
        layer = f"SurfaceView[{root}](BLAST)#731"
        capture_gpu_layers.check_scene_layer([root + "#730", layer], "panel=2880x1620 buffer=1280x720")
        for data in ([root + "#730"], ["Background for " + layer],
                     [layer.replace("turnip/", "turnip.other/")], [layer, layer + "0"]):
            with self.assertRaises(RuntimeError):
                capture_gpu_layers.check_scene_layer(data, "panel=2880x1620 buffer=1280x720")
        with self.assertRaises(RuntimeError):
            capture_gpu_layers.check_scene_layer([layer], "panel=2880x1800 buffer=1280x800")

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

    def test_trace_only_disables_queries_for_fixed_pose_and_route(self):
        for scene, pose in ((["--pose", "111"], 111), (["--route-start", "102"], -1)):
            dest = self.root / str(pose)
            args = ["capture", "--serial", "test", "--out", str(dest), "--trace-only",
                    "--frames", "180", *scene]
            def fake_run(path, *_):
                path.mkdir()
                lines = [f"frame_id={i} gpu_span_ms=13" for i in range(1, 301)]
                (path / "frame.log").write_text("\n".join(lines), encoding="utf-8")
                trace = ("0 +0: start_cmd_buffer\n1 +1: start_render_pass attachment_count=6\n"
                         "2 +1: end_render_pass tiledRender=false, drawCount=4\n3 +1: end_cmd_buffer\n")
                (path / "trace.txt").write_text(trace * 300, encoding="utf-8")

            with patch("sys.argv", args), patch.object(capture_gpu_layers, "Device") as device, patch("builtins.print"):
                device.return_value.shell.return_value = "0"
                device.return_value.run.side_effect = fake_run
                capture_gpu_layers.main()
                out = dest / "traceOnly"
                device.return_value.run.assert_called_once_with(out, "detail", pose, 300, 0)
                self.assertEqual(json.loads((out / "paths.json").read_text())["modes"], {"SYSMEM": 180})

    def test_route_is_a_single_timing_run(self):
        dest = self.root / "motion"
        def fake_run(path, *_):
            path.mkdir()
            lines = [f"frame_id={i} gpu_span_ms=13\npresent_id={i} actual_ns={i*16666667}"
                     for i in range(1, 301)]
            (path / "frame.log").write_text("\n".join(lines), encoding="utf-8")

        args = ["capture", "--serial", "test", "--out", str(dest), "--route", "--frames", "180"]
        with patch("sys.argv", args), patch.object(capture_gpu_layers, "Device") as device, patch("builtins.print"):
            device.return_value.shell.return_value = "0"
            device.return_value.run.side_effect = fake_run
            capture_gpu_layers.main()
            device.return_value.run.assert_called_once_with(dest / "route", "timing", -1, 300, 10)
        data = json.loads((dest / "route" / "data.json").read_text(encoding="utf-8"))
        self.assertEqual(data["L4"]["gpu_ms"]["n"], 180)
        self.assertEqual(data["L4"]["slowest_frames"][0]["frame_id"], 121)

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
        self.assertEqual(l4["slowest_frames"][0], dict(
            frame_id=3, gpu_ms=17.0, present_ms=None, pass_ms={"TileDeferred": 14.0}))
        self.assertEqual(l4["slowest_frames"][-1]["present_ms"], 16.0)
        self.assertIn("17.000", report_gpu_layers.peak_table(l4))
        self.assertEqual(l4["pass_at_slow_frames_ms"]["TileDeferred"]["p50"], 14.0)

    def test_sparse_shadow_spike_survives_percentiles(self):
        rows = [f"frame_id={i} gpu_span_ms={24 if i == 101 else 13}" for i in range(1, 201)]
        rows += ["pass_gpu\t101\tCSMShadow\t11.5", "pass_gpu\t100\tCSMShadow\t0.05"]
        _, stats = frame_stats(self.file("route.log", "\n".join(rows)), 0, 200)
        self.assertEqual(stats["gpu_ms"]["p99"], 13)
        self.assertEqual(len(stats["slowest_frames"]), 10)
        self.assertEqual(stats["slowest_frames"][0]["pass_ms"], {"CSMShadow": 11.5})
        self.assertEqual(stats["slowest_frames"][1]["frame_id"], 1)
        self.assertEqual(stats["slowest_frames"][1]["pass_ms"], {})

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

    def test_concurrent_binning_can_be_logged_before_the_render_pass(self):
        trace = self.file("cb", """0 +0: start_cmd_buffer
1 +1: start_concurrent_binning_ib
1000001 +1000000: end_concurrent_binning_ib
1000002 +1: start_render_pass attachment_count=6
2000002 +1000000: end_render_pass tiledRender=true, drawCount=5
2000003 +1: end_cmd_buffer""")
        report = trace_stats(trace, {}, 0, 1)
        self.assertEqual(report["event_ms"]["concurrent_binning_ib"]["p50"], 1)
        self.assertEqual(report["render_paths"][0]["binning_passes"]["p50"], 0)
        self.assertEqual(report["render_paths"][0]["render_pass_ms"]["p50"], 1)

    def test_draw_replays_are_grouped_by_render_path(self):
        def frame(tiled, draws, tiles, cb_reason=None):
            trace = ["0 +0: start_cmd_buffer", "1 +1: start_render_pass attachment_count=6"]
            if cb_reason is not None:
                trace[-1] += f", cbDisableReason={cb_reason}, width=1280"
            for i in range(tiles + 1):
                event = "draw_ib_sysmem" if not tiled else ("binning_ib" if i == 0 else "draw_ib_gmem")
                trace.append(f"2 +1: start_{event}")
                trace.extend(["3 +1: start_draw", "4 +1: end_draw"] * draws)
                trace.append(f"5 +1: end_{event}")
            trace.append(f"6 +1: end_render_pass tiledRender={str(tiled).lower()}, drawCount={draws}")
            trace.append("7 +1: end_cmd_buffer")
            return "\n".join(trace) + "\n"

        trace = self.file("mixed", frame(False, 2, 0, "warmup") + frame(False, 4, 0)
                          + frame(True, 5, 14, "vtx-stats query is running")
                          + frame(False, 5, 0) + frame(True, 5, 14, ""))
        report = trace_stats(trace, {}, 1, 4)
        paths = {(p["mode"], p["draw_count"]): p for p in report["render_paths"]}
        self.assertEqual(set(paths), {("SYSMEM", 4), ("SYSMEM", 5), ("GMEM", 5)})
        tiled = paths["GMEM", 5]
        self.assertEqual(tiled["frames"], 2)
        self.assertEqual(tiled["draw_events"]["p50"], 75)
        self.assertEqual(tiled["binning_passes"]["p50"], 1)
        self.assertEqual(tiled["tile_passes"]["p50"], 14)
        self.assertEqual(tiled["concurrent_binning_disable_reasons"],
                         {"vtx-stats query is running": 1, "unspecified": 1})
        self.assertEqual(paths["SYSMEM", 4]["concurrent_binning_disable_reasons"], {"unreported": 1})
        self.assertEqual(paths["SYSMEM", 5]["draw_events"]["p50"], 5)
        self.assertEqual(paths["SYSMEM", 4]["tile_passes"]["p50"], 0)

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
