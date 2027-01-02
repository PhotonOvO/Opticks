import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import MagicMock, patch

from capture_qp import capture, surface_trace
from qp_timeline import FREQ, align, clock_window, identify, read_samples, summarize
from surface_switches import correlate
from test_tile_route import sample


OFFSET = 9_000_000_000


def calibration(i, offset=OFFSET):
    tick = i * 192_000
    return f"P1clock {offset + i * 10_000_000} {tick} {tick} {tick + 115_200} 0\n"


class TimelineTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.log = self.folder / "log.txt"
        self.trace = self.folder / "trace.txt"
        self.samples = self.folder / "qp.csv"
        self.log.write_text(calibration(1, OFFSET - 1_000_000_000) + calibration(1) + calibration(2))
        self.trace.write_text((sample(1) + sample(2)).replace("fs_sha1=2,", "vs_sha1=a, fs_sha1=2,"))
        self.entries = {0: dict(entry="vertexMdiMain", digest="a"),
                        1: dict(entry="fragmentOpaqueMain", digest="2")}
        (self.folder / "frame.log").write_text("frame_id=1 gpu_span_ms=5.0\nframe_id=2 gpu_span_ms=5.0\n")
        self.samples.write_text(f"before_ns,after_ns,{FREQ}\n" +
                                "".join(f"{OFFSET + i * 1000},{OFFSET + i * 1000 + 10000},645\n"
                                        for i in (9000, 11400, 11550, 11710, 11800, 21400, 21600, 27000)))

    def test_surface_overlap_requires_matching_clocks_and_coverage(self):
        self.trace.write_text((sample(1, switch=(220608, 222720)) + sample(2)).replace(
            "fs_sha1=2,", "vs_sha1=a, fs_sha1=2,"))
        _, _, epoch = align(self.folder, self.entries)
        info = self.folder / "route_info.json"
        info.write_text(json.dumps({"epochs": [epoch]}))
        layer = "Layername: com.opticks.turnip/android.app.NativeActivity#8"
        events = [(OFFSET, 1, 1, layer), (OFFSET + 35_000_000, 1, 1, layer)]
        route = [dict(frame=1, switch_min_ms=.11), dict(frame=2, switch_min_ms=0)]
        with patch("surface_switches.load_route", return_value=route), \
                patch("surface_switches.surface_events", return_value=events), \
                patch("surface_switches.query", return_value=[]):
            summary, matches = correlate(self.folder, "tp", 0, 1)
            self.assertEqual(summary["frames"], 2)
            self.assertEqual(summary["aligned"], {"unmatched": 1})
            self.assertEqual(summary["draw_only"], {})
            self.assertFalse(matches[0]["draw_only"])
            self.assertEqual(matches[0]["away_ns"], OFFSET + 11_490_000)
            events.pop()
            with self.assertRaisesRegex(ValueError, "layer markers"):
                correlate(self.folder, "tp", 0, 1)
            epoch["offset_ns"] += 1000
            info.write_text(json.dumps({"epochs": [epoch]}))
            with self.assertRaisesRegex(ValueError, "submission clocks"):
                correlate(self.folder, "tp", 0, 1)

    def test_sample_positions_use_the_outer_calls_without_padding(self):
        frames, rows, _ = align(self.folder, self.entries)
        inside = [row for row in rows if row["opaque"]]
        # Opaque spans 11.30 to 11.80 ms. The calls bracket 11.40 to
        # 11.56 ms and 11.55 to 11.72 ms. The guard is for selection only.
        self.assertAlmostEqual(inside[0]["opaque_center"], .36)
        self.assertAlmostEqual(inside[0]["opaque_span"], .32)
        self.assertAlmostEqual(inside[1]["opaque_center"], .67)
        self.assertAlmostEqual(inside[1]["opaque_span"], .34)
        self.assertTrue(any(not r["opaque"] for r in rows))
        for r in rows:
            if not r["opaque"]:
                self.assertIsNone(r["opaque_center"])
                self.assertIsNone(r["opaque_span"])
        for i, r in enumerate(inside):
            r["% Vertex Fetch Stall"] = [88, 77, 91][i]
        stats = summarize(frames, rows)[0]
        self.assertNotIn("opaque_center", stats["measurements"])
        diff = stats["last_minus_first"]
        self.assertEqual(diff["% Vertex Fetch Stall"]["n"], 1)
        self.assertEqual(diff["% Vertex Fetch Stall"]["p50"], -11)
        self.assertAlmostEqual(diff["opaque_center"]["mean"], .31)
        inside[0][FREQ] -= 4
        stats = summarize(frames, rows)[0]
        self.assertEqual(stats["matched"], 2)
        self.assertFalse(stats["last_minus_first"])

    def test_first_last_contrast_counts_draws_and_skips_switches(self):
        self.samples.write_text(f"before_ns,after_ns,{FREQ},test_metric\n" +
                                "".join(f"{OFFSET + i*1000},{OFFSET + i*1000 + 10000},645,{value}\n"
                                        for i, value in [(9000, 0), (11350, 0), (11400, 1), (11500, 3),
                                                         (11600, 2), (11700, 9), (21350, 0), (21400, 12),
                                                         (21600, 2), (27000, 0)]))
        frames, rows, _ = align(self.folder, self.entries)
        stats = summarize(frames, rows)[0]["last_minus_first"]["test_metric"]
        self.assertEqual((stats["n"], stats["mean"]), (2, -1))
        frames[1]["opaque_switch_ms"] = .01
        stats = summarize(frames, rows)[0]["last_minus_first"]["test_metric"]
        self.assertEqual((stats["n"], stats["mean"]), (1, 8))
        rows[1][FREQ] = 0
        self.assertFalse(summarize(frames, rows, tolerance=700)[0]["last_minus_first"])

    def test_outer_brackets_and_reset(self):
        frames, rows, info = align(self.folder, self.entries)
        self.assertEqual(info["offset_ns"], OFFSET)
        self.assertEqual(sum(info["interval_counts"].values()), 7)
        self.assertEqual([r["sample"] for r in rows if r["opaque"]], [2, 3, 6])
        self.assertEqual([f["opaque_samples"] for f in frames], [2, 1])
        self.assertEqual(summarize(frames, rows, 645)[0]["matched"], 2)
        self.assertEqual(summarize(frames, rows, 710)[0]["matched"], 0)
        rows[0][FREQ] = 641
        self.assertEqual(summarize(frames, rows, 645)[0]["matched"], 1)
        self.assertEqual(summarize(frames, rows)[0]["matched"], 2)

    def test_draw_snapshot_survives_another_switch_before_pass_end(self):
        first = sample(1, switch=(268800, 270720)).replace(
            "end_draw\n", "end_draw p0Away=220608, p0Back=222720\n")
        self.trace.write_text((first + sample(2)).replace("fs_sha1=2,", "vs_sha1=a, fs_sha1=2,"))
        frames, rows, info = align(self.folder, self.entries)
        self.assertAlmostEqual(frames[0]["opaque_switch_ms"], .11)
        self.assertAlmostEqual(frames[0]["command_switch_ms"], .21)
        self.assertEqual(info["interval_counts"]["switched"], 2)
        self.assertEqual(summarize(frames, rows)[0]["matched"], 1)
        (self.folder / "route_info.json").write_text(json.dumps({"epochs": [info]}))
        layer = "Layername: com.opticks.turnip/android.app.NativeActivity#8"
        events = [(OFFSET, 1, 1, layer), (OFFSET + 35_000_000, 1, 1, layer)]
        with patch("surface_switches.load_route", return_value=[dict(frame=1, switch_min_ms=.21)]), \
                patch("surface_switches.surface_events", return_value=events), \
                patch("surface_switches.query", return_value=[]):
            summary, matches = correlate(self.folder, "tp", 0, 1)
        self.assertEqual(summary["draw_only"], {"unmatched": 1})
        self.assertAlmostEqual(summary["draw_only_ms"], .11)
        self.assertEqual([item["draw_only"] for item in matches], [True, False])

    def test_draw_snapshot_cannot_replace_render_pass_clock(self):
        trace = self.trace.read_text().replace("end_draw\n", "end_draw p0Away=220608, p0Back=222720\n")
        self.trace.write_text(trace.replace("p0Now=284160", "missing=284160"))
        with self.assertRaisesRegex(ValueError, "Missing render pass clock"):
            align(self.folder, self.entries)

    def test_switch_not_prorated(self):
        self.trace.write_text((sample(1, switch=(220608, 222720)) + sample(2)).replace(
            "fs_sha1=2,", "vs_sha1=a, fs_sha1=2,"))
        frames, rows, info = align(self.folder, self.entries)
        self.assertAlmostEqual(frames[0]["opaque_switch_ms"], .11)
        self.assertEqual(info["interval_counts"]["switched"], 2)
        self.assertEqual(summarize(frames, rows)[0]["matched"], 1)

    def test_read_range_keeps_indices_and_does_not_cross_boundaries(self):
        header, data = self.samples.read_text().split("\n", 1)
        self.samples.write_text(f"{header}\n100000,110000,500\n{data}99000000000,99000000010,500\n")
        _, rows, info = align(self.folder, self.entries, read_range=(1, 8))
        self.assertEqual(info["samples"], 7)
        self.assertEqual([r["sample"] for r in rows if r["opaque"]], [3, 4, 7])
        for bad in ((-1, 8), (8, 8), (0, 10)):
            with self.assertRaisesRegex(ValueError, "read range"):
                align(self.folder, self.entries, read_range=bad)

    def test_motion_joins_same_frame_and_rejects_double_counting(self):
        import route_pressure
        import tile_route
        for i, name in enumerate(tile_route.COMPUTE + tile_route.FRAGMENT):
            self.entries[name] = dict(entry=name, digest=str(i))
        with (self.folder / "frame.log").open("a") as stream:
            stream.write("route_clock 1 119.99\nroute_clock 2 120.01\n"
                         "pass_gpu\t1\tTileDeferred\t4.25\npass_gpu\t2\tTileDeferred\t4.25\n")
        frames, report = route_pressure.counters(self.folder, self.entries, None)
        self.assertEqual(report["kind"], "counters")
        self.assertEqual([r["second"] for r in frames], [119, 0])
        self.assertEqual(frames[0]["opaque_net_ms"], .5)
        self.assertEqual(frames[0]["lighting_net_ms"], .5)
        self.assertAlmostEqual(frames[0]["cmd_gap_ms"], .2)
        self.assertEqual(frames[0]["switch_min_ms"], 0)
        self.assertEqual(frames[1]["switch_max_ms"], 0)
        self.assertEqual(frames[0][FREQ], 645)
        self.assertNotIn("opaque_center", frames[0])
        self.assertNotIn("opaque_span", frames[0])
        with self.assertRaisesRegex(ValueError, "Overlapping"):
            route_pressure.counters(self.folder, self.entries, [(0, 7), (0, 7)])

    def test_bad_snapshot_excludes_whole_frame(self):
        self.trace.write_text(self.trace.read_text().replace("p0Now=284160", "p0Now=0"))
        frames, rows, info = align(self.folder, self.entries)
        self.assertEqual(info["snapshot_rejected_frames"], [1])
        self.assertEqual([f["frame"] for f in frames], [2])
        self.assertTrue(all(r["frame"] == 2 for r in rows))

    def test_calibration_gaps_do_not_shift_ordinals(self):
        windows = [(0, 1000), (4000, 5000)]
        self.assertEqual(identify([(1, 999), (2000, 3000), (4001, 4999)], windows),
                         (0, 3, {0, 2}, 1))
        with self.assertRaisesRegex(ValueError, "unique"):
            identify(windows * 2, windows)
        with self.assertRaisesRegex(ValueError, "unique"):
            identify([(1, 999), (4000, 5001)], windows)
        with self.assertRaisesRegex(ValueError, "clock epoch"):
            clock_window(calibration(1) + calibration(2, OFFSET + 500000), read_samples(self.samples))

    def test_isolated_late_retirement_is_excluded_without_shifting_frames(self):
        commands = [(1, 999), (2001, 2999), (2_000_001, 2_000_999)]
        windows = [(0, 1000), (2000, 1_120_000), (2_000_000, 2_001_000)]
        self.assertEqual(identify(commands, windows), (0, 3, {0, 2}, 1))
        for invalid in (windows[:2], windows[1:], [windows[0], (2000, 2_000_010), windows[-1]]):
            with self.subTest(invalid=invalid), self.assertRaisesRegex(ValueError, "unique"):
                identify(commands, invalid)
        for bad in [(1999, 2999), (2001, 1_120_001), (120_000, 121_000)]:
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "unique"):
                identify([commands[0], bad, commands[-1]], windows)

    def test_late_retirement_removes_counter_rows_and_frame(self):
        # One millisecond extra between command end and KGSL retirement.
        self.log.write_text(calibration(1) + calibration(2).replace("499200 ", "518400 ") + calibration(3))
        self.trace.write_text((sample(1) + sample(2) + sample(3)).replace("fs_sha1=2,", "vs_sha1=a, fs_sha1=2,"))
        with self.samples.open("a") as out:
            for us in (31400, 31600, 37000):
                out.write(f"{OFFSET + us * 1000},{OFFSET + us * 1000 + 10000},645\n")
        with (self.folder / "frame.log").open("a") as out:
            out.write("frame_id=3 gpu_span_ms=5.0\n")
        frames, rows, info = align(self.folder, self.entries)
        self.assertEqual(info["unanchored_frames"], 1)
        self.assertEqual(info["unanchored_frame_ids"], [2])
        self.assertEqual([f["frame"] for f in frames], [1, 3])
        self.assertEqual({r["frame"] for r in rows}, {1, 3})

    def test_reject_unknown_or_ambiguous_program_and_wrong_sweep(self):
        with self.assertRaisesRegex(ValueError, "mode"):
            align(self.folder, self.entries, 35)
        self.entries[2] = dict(digest="2", entry="grassSurface")
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            align(self.folder, self.entries)

    def test_reject_invalid_reads(self):
        header = f"before_ns,after_ns,{FREQ}"
        for text in (f"{header}\n1,2,4\n2,3,4", f"{header}\n1,2,nan\n3,4,2",
                     f"{header}\n2,1,3\n3,4,1", f"{header}\n1,2,3\n3,4,",
                     f"{header},{FREQ}\n1,2,3,3\n3,4,2,2", f"{header}\n1,2,3",
                     f"{header},opaque_center\n1,2,3,4\n3,4,5,6"):
            self.samples.write_text(text)
            with self.subTest(text=text), self.assertRaises(ValueError):
                read_samples(self.samples)

    def test_surface_capture_scoped_to_sampler(self):
        device = MagicMock(adb=["adb"])
        with patch("capture_qp.subprocess.Popen") as popen, patch("capture_qp.subprocess.run") as pull:
            job = popen.return_value
            job.wait.return_value = job.poll.return_value = 0
            def write_trace(*args, **kwargs):
                (self.folder / "trace.pftrace").write_bytes(b"test")
            pull.side_effect = write_trace
            with surface_trace(device, self.folder, 17500):
                self.assertTrue(popen.called)
                pull.assert_not_called()
            config = (self.folder / "perfetto.pbtxt").read_text()
            self.assertIn("duration_ms: 17500", config)
            self.assertIn("android.surfaceflinger.frametimeline", config)
            remote = pull.call_args.args[0][-2]
            self.assertIn("/data/misc/perfetto-traces/opticks-", remote)
            device.shell.assert_called_once_with("rm -f " + remote)

    def test_surface_failure_preserves_sampler_error(self):
        device = MagicMock(adb=["adb"])
        with patch("capture_qp.subprocess.Popen") as popen, patch("capture_qp.subprocess.run") as pull:
            job = popen.return_value
            job.wait.return_value = job.poll.return_value = 1
            with self.assertRaisesRegex(RuntimeError, "sample lost"):
                with surface_trace(device, self.folder, 1000):
                    raise RuntimeError("sample lost")
            pull.assert_not_called()
            device.shell.assert_called_once()
        for duration in (-1, 0, 120001):
            with self.assertRaises(ValueError):
                with surface_trace(device, self.folder, duration):
                    self.fail("invalid duration")

    def test_sampler_cleanup_after_failure(self):
        sdk_lib = self.folder / "bin/arm64-v8a/libQProfilerInterface.so"
        sdk_lib.parent.mkdir(parents=True)
        sdk_lib.touch()
        sampler = self.folder / "sample_qprofiler"
        sampler.touch()
        device = MagicMock(adb=["adb"])
        device.shell.side_effect = ["0", "home/.Launcher", "", "", ""]
        device.focus.return_value = "example home/.Launcher}"
        device.run.side_effect = lambda *args, **kw: kw["on_warmup"]()
        with patch("capture_qp.subprocess.run"), patch("capture_qp.record", side_effect=TimeoutError):
            with self.assertRaises(TimeoutError):
                capture(device, self.folder / "out", sampler, self.folder, 0, 1000, 1000)
        commands = [c.args[0] for c in device.shell.call_args_list]
        self.assertEqual(len(commands), 5)
        remote = commands[2].split()[1]
        self.assertTrue(remote.startswith("/data/local/tmp/opticks-qp-"))
        self.assertEqual(commands[-1], f"rm -f {remote}/sample_qprofiler {remote}/{sdk_lib.name} && rmdir {remote}")
