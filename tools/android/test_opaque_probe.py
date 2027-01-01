import tempfile
import unittest
from pathlib import Path

from opaque_probe import (DEPTH_DELTAS, FRONT_DELTAS, SWEEPS, analyze_switches,
                          extract, geometry_stats, paired_deltas, split_stats, sweep_workload)


class DrawSplitTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "frames.log"
        self.log = "".join(
            f"split_mode {frame} {mode}\n[FrameTrace] frame_id={frame} gpu_span_ms={frame}.0\n"
            f"pass_gpu\t{frame}\tTileDeferred\t4.125\n"
            f"[FrameTrace] workload={frame} scope=OpaqueMDI ia_vertices=30 ia_primitives=10 "
            f"vs={frame} clip_in=10 clip_out=5 fs=50 cs=0\n"
            for frame, mode in enumerate((2, 3, 0, 1, 1, 0, 3, 2), 1))
        self.path.write_text(self.log)

    def test_reports_per_variant_timing_and_counts(self):
        timing = split_stats(self.path, 0, 8)
        self.assertEqual(timing["original"]["gpu_ms"]["p95"], 6.0)
        self.assertNotIn("vs", timing["empty"])
        counts = split_stats(self.path, 0, 8, workload=True)
        self.assertEqual(counts["first_triangle"]["vs"]["p95"], 7)
        self.assertEqual(counts["halves"]["ia_primitives"]["n"], 2)

    def test_rejects_partial_or_misaligned_windows(self):
        with self.assertRaises(ValueError):
            split_stats(self.path, 0, 7)
        for text in (self.log.replace("split_mode 1 2", "split_mode 1 3"),
                     self.log.replace("scope=OpaqueMDI", "scope=AlphaMDI", 1),
                     self.log + "split_mode 1 2\n"):
            self.path.write_text(text)
            with self.assertRaises(ValueError):
                split_stats(self.path, 0, 8, workload=True)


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

    def test_draw_snapshots_preserve_earlier_switches_once(self):
        # A later display switch replaces the first pair by render-pass end.
        trace = sample(2_000_000, 21120, 36480).replace(
            "end_draw \n", "end_draw p0Away=9600, p0Back=14400\n")
        self.path.write_text(trace)
        _, pairs, clock_error = extract(self.path)
        self.assertEqual(pairs, [(500000, 750000), (1100000, 1900000)])
        self.assertEqual(clock_error, [0])

    def test_reject_future_partial_reversed_or_zero_draw_snapshots(self):
        for marker in ("p0Away=1, p0Back=20000", "p0Away=9600", "p0Away=3, p0Back=2",
                       "p0Away=0, p0Back=1"):
            self.path.write_text(sample(2_000_000).replace("end_draw \n", f"end_draw {marker}\n"))
            self.assertEqual(extract(self.path)[1], [])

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

    def test_frame_switches_rank_by_whole_frame_not_pass_duration(self):
        self.path.write_text(sample(2_000_000, 21120, 36480)
                             + sample(4_001_000, draw=4_000_000, ib=4_000_300))
        log = self.path.with_name("frame.log")
        a = "frame_id=1 gpu_span_ms=6.2\npass_gpu 1 TileDeferred 3.0\n"
        b = "frame_id=2 gpu_span_ms=8.0\npass_gpu 2 TileDeferred 2.0\n"
        log.write_text(b + a)
        stats = analyze_switches(self.path, 0, 2, frame_log=log)["frame_switches"]
        self.assertEqual(stats["all_frames"]["with_switch"], 1)
        self.assertEqual(stats["slowest_5pct"]["with_switch"], 0)
        self.assertAlmostEqual(stats["rows"][0]["tail_ms"], .8)
        for content, message in ((b, "Incomplete"), (a + a + b, "Duplicate"),
                                 (a.replace("3.0", "0.2") + b, "disagree")):
            log.write_text(content)
            with self.assertRaisesRegex(ValueError, message):
                analyze_switches(self.path, 0, 2, frame_log=log)

    def test_clipped_overlap_and_clock_reset(self):
        self.path.write_text(sample(2_000_000, 9600, 28800) +
                             sample(4_000_000, 66000, 64000, 3_000_000, 3_001_000))
        result = analyze_switches(self.path, 0, 2)
        self.assertEqual(result["pairs_in_trace"], 1)
        self.assertEqual(result["opaque_with_switch"], 1)
        self.assertAlmostEqual(result["long_overlap_ms"]["p95"], .5)

    def test_draw_windows_partition_switch_and_ignore_warmup(self):
        # Four draws from 3.0 to 3.7 ms. One switch spans grass, the transition,
        # lighting and part of the tail. The prior frame has no full draw markers.
        markers = "".join(f"{start} +1: start_draw count=1\n{start+100000} +1: end_draw \n"
                          for start in range(3_000_000, 3_800_000, 200_000))
        scene = sample(4_000_000, 66240, 72960, 3_700_000, 3_701_000)
        scene = scene[:scene.index("3699500 ")] + markers + scene[scene.index("4000000 "):]
        trace = sample(2_000_000) + scene + sample(6_000_000, 66240, 72960, 5_700_000, 5_701_000)
        log = self.path.with_suffix(".log")
        log.write_text("frame_id=1 gpu_span_ms=4.0\npass_gpu 1 TileDeferred 3.0\n"
                       "frame_id=2 gpu_span_ms=5.0\npass_gpu 2 TileDeferred 3.0\n")
        self.path.write_text(trace)
        result = analyze_switches(self.path, 1, 1, frame_log=log)
        draws = result["draw_windows"]
        self.assertEqual(draws["AlphaMDI"]["all_frames"]["with_switch"], 0)
        self.assertEqual(draws["Lighting"]["remaining"]["frames"], 0)
        for label, elapsed in (("GrassSurface", .05), ("to_lighting", .1),
                               ("Lighting", .1), ("tail", .1)):
            self.assertAlmostEqual(draws[label]["slowest_5pct"]["observed_switch_ms"]["mean"], elapsed)
        self.assertAlmostEqual(sum(d["all_frames"]["gross_ms"]["mean"] for d in draws.values()), 1.)
        self.assertAlmostEqual(sum(d["all_frames"]["unmatched_ms"]["mean"] for d in draws.values()), .65)
        self.path.write_text(trace.replace("3600000 +1: start_draw", "3450000 +1: start_draw"))
        with self.assertRaisesRegex(ValueError, "Unordered draw"):
            analyze_switches(self.path, 1, 1, frame_log=log)
        self.path.write_text(trace.replace("3600000 +1: start_draw", "3600000 +1: missing"))
        self.assertNotIn("draw_windows", analyze_switches(self.path, 1, 1, frame_log=log))

    def test_no_fake_confirmation(self):
        self.path.write_text(sample(2_000_000))
        result = analyze_switches(self.path, 0, 1)
        self.assertEqual(result["long_with_switch"], 0)
        self.assertEqual(result["pairs_in_trace"], 0)
        self.assertAlmostEqual(result["long_unmatched_ms"]["p50"], 1.)

    def test_command_window_clips_unknown_timer_edges_and_late_markers(self):
        # Frame GPU timer covers 2.9 of the 3 ms command. The switch from
        # 1.9 to 3.1 ms is first seen in a later render pass. Its first
        # 0.1 ms overlaps the main window, then at least 0.9 ms is visible.
        log = self.path.with_suffix(".log")
        log.write_text("frame_id=1 gpu_span_ms=2.9\npass_gpu 1 TileDeferred 1.1\n")
        first = "0 +1: start_cmd_buffer\n" + sample(2_000_000)
        late = "3000000 +1: end_cmd_buffer\n" + sample(5_000_000, 36480, 59520, 4_000_000, 4_001_000)
        self.path.write_text(first + late + late)
        result = analyze_switches(self.path, 0, 1, frame_log=log)
        windows = result["command_windows"]
        self.assertEqual(windows["slowest_5pct"]["after"]["with_switch"], 1)
        self.assertEqual(windows["remaining"]["frames"], 0)
        row = windows["rows"][0]
        self.assertEqual(row["before_ms"], 0)
        self.assertAlmostEqual(row["main_ms"], .1)
        self.assertAlmostEqual(row["after_ms"], .89995)
        self.assertAlmostEqual(row["lower_ms"], .99995)
        self.assertAlmostEqual(row["upper_ms"], 1.1)
        self.path.write_text(first + late.replace("3000000 +1", "2700000 +1"))
        with self.assertRaisesRegex(ValueError, "Command timestamps"):
            analyze_switches(self.path, 0, 1, frame_log=log)

    def test_command_window_requires_one_scene_and_both_boundaries(self):
        log = self.path.with_suffix(".log")
        log.write_text("frame_id=1 gpu_span_ms=2.0\npass_gpu 1 TileDeferred 1.1\n")
        start = "0 +1: start_cmd_buffer\n"
        end = "3000000 +1: end_cmd_buffer\n"
        scene = sample(2_000_000, 9600, 28800)
        for trace in (start + scene, scene + end, start + scene + scene + end):
            self.path.write_text(trace)
            self.assertNotIn("command_windows", analyze_switches(self.path, 0, 1, frame_log=log))
        self.path.write_text(start + scene + end)
        row = analyze_switches(self.path, 0, 1, frame_log=log)["command_windows"]["rows"][0]
        self.assertEqual(row["before_ms"], 0)
        self.assertAlmostEqual(row["lower_ms"], row["main_ms"])
        self.assertAlmostEqual(row["upper_ms"], 1.)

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

    def test_full_depth_sweep(self):
        tags = [1, 2, 3, 4, 5, 6, 7, 8, 8, 7, 6, 5, 4, 3, 2, 1, 0, 0]
        self.path.write_text("".join(f"geometry_probe {i} {slot}\n"
                                     for i, slot in enumerate(tags, 1)))
        raw = [10 + i for i in tags]
        clean = raw.copy()
        clean[4] -= 1
        groups = geometry_stats(self.path, 0, raw, clean, SWEEPS[25])
        self.assertEqual(groups[0]["with_switch"], 1)
        self.assertEqual(groups[0]["observed_switch_ms"]["mean"], .5)
        self.assertEqual(groups[20]["gross_ms"]["p50"], 13)
        self.assertEqual(groups[24]["unmatched_ms"]["p50"], 18)
        self.assertEqual(groups[24]["with_switch"], 0)
        programs = [("abcd", "ef01")] * len(tags)
        groups = geometry_stats(self.path, 0, raw, clean, SWEEPS[25], programs)
        self.assertEqual(groups[20]["vs_hash"], "abcd")
        for i, tag in enumerate(tags):
            if tag == 3:
                programs[i] = ("abcd", "1234")
        with self.assertRaisesRegex(ValueError, "reference VS"):
            geometry_stats(self.path, 0, raw, clean, SWEEPS[25], programs)

    def test_shader_hash_extraction(self):
        shaders = []
        self.path.write_text(sample(2_000_000).replace(
            "count=1", "count=1, vs_sha1=abcd, tcs_sha1=, fs_sha1=1234,"))
        extract(self.path, shaders)
        self.assertEqual(shaders, [("abcd", "1234")])

    def test_paired_depth_deltas(self):
        # Ignore incomplete cycles and cancel linear drift within each complete one.
        cycle = SWEEPS[25] + SWEEPS[25][::-1]
        values = [cycle[i % 18] + 2 * i for i in range(121, 175)]
        values[0] = values[-1] = 9999
        result = paired_deltas(120, values, SWEEPS[25], DEPTH_DELTAS)
        self.assertEqual(result["22-0"], dict(cycles=2, p25=22, p50=22, p75=22))
        self.assertEqual(result["14-15"]["p50"], -1)
        with self.assertRaisesRegex(ValueError, "two complete"):
            paired_deltas(120, values[:36], SWEEPS[25], DEPTH_DELTAS)

    def test_material_sweep_reuses_full_depth_programs_only(self):
        modes = SWEEPS[34]
        self.assertEqual(modes, (15, 14, 8, 20, 21, 7, 6, 0, 22))
        self.path.write_text("".join(f"geometry_probe {frame} {8 - frame % 9}\n" for frame in range(9, 18)))
        times = list(range(9, 18))
        pairs = [None] * 8 + [("vs", "fs") if m in (20, 21, 22, 0) else ("vs", str(m))
                              for m in reversed(modes)]
        result = geometry_stats(self.path, 8, times, times, modes, pairs)
        self.assertEqual(result[6]["fs_hash"], "6")
        pairs[8] = ("vs", "other")
        with self.assertRaisesRegex(ValueError, "reference"):
            geometry_stats(self.path, 8, times, times, modes, pairs)

    def test_uniform_material_sweep_rejects_relinked_program(self):
        modes = SWEEPS[35]
        self.assertEqual(modes, (0, 1, 2, 3, 4, 5, 6, 7, 9))
        self.path.write_text("".join(f"geometry_probe {i} {8 - i % 9}\n" for i in range(9, 18)))
        times = list(range(9, 18))
        programs = [("vs", "fs")] * 17
        self.assertEqual(len(geometry_stats(self.path, 8, times, times, modes, programs)), 9)
        for pair in [("smaller", "fs"), ("vs", "constant")]:
            programs[-1] = pair
            with self.assertRaisesRegex(ValueError, "same VS and FS"):
                geometry_stats(self.path, 8, times, times, modes, programs)

    def test_front_end_sweep(self):
        modes = SWEEPS[33]
        cycle = modes + modes[::-1]
        tags = [i % 18 for i in range(121, 175)]
        self.path.write_text("".join(f"geometry_probe {f} {min(t, 17 - t)}\n"
                                     for f, t in enumerate(tags, 121)))
        values = [cycle[t] for t in tags]
        shaders = [None] * 120 + [(str(14 if m == 14 else 15), "fs") for m in values]
        groups = geometry_stats(self.path, 120, values, values, modes, shaders)
        self.assertEqual(groups[28]["gross_ms"]["p50"], 28)
        result = paired_deltas(120, values, modes, FRONT_DELTAS)
        self.assertEqual(result["15-28"]["p50"], -13)
        changed = [("other", "fs") if m == 27 else pair for m, pair in zip(values, shaders[120:])]
        with self.assertRaisesRegex(ValueError, "minimal VS"):
            geometry_stats(self.path, 120, values, values, modes, [None] * 120 + changed)

    def test_sweep_workload(self):
        slots = list(range(9)) + list(reversed(range(9)))
        lines = [f"geometry_probe {i} {slot}\n"
                 f"workload={i} scope=OpaqueMDI ia_vertices=6 ia_primitives=2 "
                 f"vs=4 clip_in=2 clip_out=1 fs={slot} cs=0\n"
                 for i, slot in enumerate(slots, 18)]
        self.path.write_text("".join(reversed(lines)))
        groups = sweep_workload(self.path, 17, 18, SWEEPS[25])
        self.assertEqual(groups[0]["fs"]["p50"], 5)
        self.assertEqual(groups[20]["vs"]["n"], 2)
        self.path.write_text("".join(lines[1:]))
        with self.assertRaisesRegex(ValueError, "Missing OpaqueMDI"):
            sweep_workload(self.path, 17, 18, SWEEPS[25])
        self.path.write_text("".join(lines) + lines[0].splitlines()[1])
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            sweep_workload(self.path, 17, 18, SWEEPS[25])

    def test_front_workload_checks_empty_and_discard_controls(self):
        slots = list(range(9)) + list(reversed(range(9)))
        lines = [f"geometry_probe {i} {slot}\n"
                 f"workload={i} scope=OpaqueMDI ia_vertices={3 * n} ia_primitives={n} "
                 f"vs={3 * n} clip_in=0 clip_out=0 fs=0 cs=0\n"
                 for i, slot in enumerate(slots, 18) for n in [max(0, slot - 1)]]
        self.path.write_text("".join(lines))
        groups = sweep_workload(self.path, 17, 18, SWEEPS[33])
        self.assertEqual(groups[28]["ia_primitives"]["p50"], 1)
        for before, after, error in (("vs=0", "vs=1", "Empty draw"),
                                     ("fs=0", "fs=1", "rasterization"),
                                     ("ia_vertices=3 ", "ia_vertices=4 ", "partial triangle")):
            self.path.write_text("".join(lines).replace(before, after, 1))
            with self.assertRaisesRegex(ValueError, error):
                sweep_workload(self.path, 17, 18, SWEEPS[33])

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
