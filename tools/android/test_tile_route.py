import tempfile
import unittest
from pathlib import Path

from opaque_probe import switch_overlap
from tile_route import COMPUTE, FRAGMENT, POST_EVENTS, SEGMENTS, analyze, post_timings


def sample(ordinal, switch=(0, 0), order=(2, 3, 4, 5)):
    """One 6 ms command. The GPU frame timer covers the middle 5 ms."""
    offset = ordinal * 10_000_000

    def event(us, text):
        return f"{offset + us * 1000} +1: {text}\n"

    away, back = switch
    lines = [event(0, "start_cmd_buffer")]
    for index, start in enumerate((600, 900)):
        lines.append(event(start, f"start_compute cs_sha1={index},"))
        lines.append(event(start + 200, "end_compute"))
    lines.append(event(1200, "start_render_pass attachment_count=6,"))
    lines.append(event(4750, "end_draw_ib_sysmem"))
    for index, start in enumerate((1300, 2500, 3300, 3900)):
        lines.append(event(start, f"start_draw fs_sha1={order[index]},"))
        lines.append(event(start + 500, "end_draw"))
    lines.append(event(4800, f"end_render_pass tiledRender=false, p0Away={away}, "
                             f"p0Back={back}, p0Now={(offset + 4_800_000)*192//10000}"))
    lines.append(event(6000, "end_cmd_buffer"))
    return "".join(lines)


class TileRouteTest(unittest.TestCase):
    def post_trace(self):
        self.trace.write_text(sample(0) + sample(1))
        names = [entry for group in POST_EVENTS.values() for entry in group]
        spans = [("TileDeferred", 0, 5000)]
        spans.extend((label, 5000 + i * 1000, 5900 + i * 1000) for i, label in enumerate(names))
        log = "".join(f"pass_gpu 2 {name} 0.01\n" for name in POST_EVENTS)
        return spans, log

    def test_direct_post_keeps_final_color_and_requires_no_copy(self):
        spans, log = self.post_trace()
        trimmed = log.replace("pass_gpu 2 Present 0.01\n", "")
        row = dict(frame=2, gpu_ms=1)
        post_timings([row], [spans[:-2]], trimmed, lambda a, b: 0, direct=True)
        self.assertEqual(row["direct_present"], 1)
        self.assertEqual(row["FinalColor_net_ms"], .01)
        self.assertNotIn("Present_net_ms", row)
        self.assertNotIn("blit_image_net_ms", row)
        self.assertNotIn("render_pass/fragmentFinalColorMain_net_ms", row)
        for events, timers in [(spans, log), (spans[:-1], trimmed), (spans[:-2], log),
                               (spans[:-3], trimmed), (spans[:-2], "")]:
            with self.assertRaises(ValueError):
                post_timings([row], [events], timers, lambda a, b: 0, direct=True)
        with self.assertRaises(ValueError):
            post_timings([row], [spans[:-2]], trimmed, lambda a, b: 0)

    def test_post_switch_across_events_includes_gap_once(self):
        spans, log = self.post_trace()
        row = dict(frame=2, gpu_ms=1)
        post_timings([row], [spans], log + "pass_gpu 1 AOPass 1\n",
                     lambda a, b: max(0, min(b, 6100) - max(a, 5700)))
        self.assertAlmostEqual(row["AOPass_ms"], .01)
        self.assertAlmostEqual(row["AOPass_switch_ms"], .0004)
        self.assertAlmostEqual(row["AOPass_net_ms"], .0096)
        self.assertAlmostEqual(row["AOPass_boundary_ms"], .0081)
        self.assertAlmostEqual(row["kernelGTAO_switch_ms"], .0002)
        self.assertAlmostEqual(row["ao_gap_switch_ms"], .0001)
        self.assertAlmostEqual(row["kernelAODenoise_switch_ms"], .0001)
        self.assertAlmostEqual(row["kernelGTAO_net_ms"], .0007)
        self.assertAlmostEqual(row["ao_gap_net_ms"], 0)
        self.assertAlmostEqual(row["kernelAODenoise_net_ms"], .0008)
        self.assertAlmostEqual(row["clear_color_image_net_ms"], .0009)
        self.assertAlmostEqual(row["blit_image_net_ms"], .0009)
        self.assertEqual(row["ForwardPass_switch_ms"], 0)
        self.assertNotIn("AOPass_ms", analyze(self.trace, self.log, self.programs, 1, 1)[0][0])
        with self.assertRaisesRegex(ValueError, "post sequence"):
            analyze(self.trace, self.log, self.programs, 1, 1, post=True)

    def test_post_rejects_inverted_or_overlapping_ao_dispatches(self):
        spans, log = self.post_trace()
        for begin, end in [(5899, 6900), (6000, 5999), (6000, 6000)]:
            spans[2] = ("kernelAODenoise", begin, end)
            with self.assertRaisesRegex(ValueError, "AO dispatch"):
                post_timings([dict(frame=2, gpu_ms=1)], [spans], log, lambda a, b: 0)

    def test_post_requires_exact_tail_and_matching_timers(self):
        spans, log = self.post_trace()
        for events, text in ((spans[:-1], log), (spans + spans[-1:], log),
                             (spans[:1] + spans[2:3] + spans[1:2] + spans[3:], log),
                             (spans, log + log), (spans, log.split("pass_gpu 2 Present")[0]),
                             (spans, log.replace("AOPass 0.01", "AOPass 0.001"))):
            with self.subTest(tail=len(events), log=text), self.assertRaises(ValueError):
                post_timings([dict(frame=2, gpu_ms=1)], [events], text, lambda a, b: 0)

    def test_executed_variants_track_reordered_draws_and_shared_shaders(self):
        self.programs[6] = dict(entry="fragmentHdrMain", digest="6")
        self.programs[7] = dict(self.programs[6])
        self.trace.write_text(sample(0) + sample(1, order=(4, 2, 3, 6)))
        rows, stats = analyze(self.trace, self.log, self.programs, 0, 2, programs=True, gaps=True)
        self.assertEqual([r["lighting_digest"] for r in rows], ["5", "6"])
        self.assertEqual([r["opaque_digest"] for r in rows], ["2", "2"])
        self.assertEqual([r["grassClear_digest"] for r in rows], ["0", "0"])
        variants = stats["programs"]["lighting"]
        self.assertEqual(variants["6"]["executables"], [6, 7])
        self.assertEqual(variants["6"]["lighting_ms"]["n"], 1)
        self.assertEqual(variants["6"]["gpu_ms"]["p95"], 5.5)
        self.assertEqual(variants["5"]["slow_frames"], 0)
        self.assertEqual(variants["6"]["slow_frames"], 1)

    def test_program_warmup_and_opt_in(self):
        self.trace.write_text(sample(0, order=(2, 3, 4, 9)) + sample(1))
        rows, stats = analyze(self.trace, self.log, self.programs, 1, 1)
        self.assertNotIn("lighting_digest", rows[0])
        self.assertNotIn("programs", stats)
        rows, stats = analyze(self.trace, self.log, self.programs, 1, 1, programs=True)
        self.assertEqual(rows[0]["lighting_digest"], "5")
        self.assertEqual(stats["programs"]["lighting"]["5"]["gpu_ms"]["n"], 1)

    def test_ambiguous_digest_does_not_choose_last_entry(self):
        self.trace.write_text(sample(0))
        self.programs = {"extra": dict(entry="other", digest="5"), **self.programs}
        with self.assertRaisesRegex(ValueError, "four matching"):
            analyze(self.trace, self.log, self.programs, 0, 1, programs=True)

    def test_top_level_gaps_exclude_nested_draws_and_command_edges(self):
        # The GPU is switched out from .85 to 1.15 ms across two gaps.
        self.trace.write_text(sample(0, (16320, 22080)) + sample(1))
        rows, stats = analyze(self.trace, self.log, self.programs, 0, 2, gaps=True)
        self.assertEqual(rows[0]["cmd_gap_count"], 2)
        self.assertAlmostEqual(rows[0]["cmd_gap_ms"], .1)
        self.assertAlmostEqual(rows[0]["cmd_gap_switch_ms"], .1)
        self.assertAlmostEqual(rows[1]["cmd_gap_ms"], .2)
        transitions = stats["command_gaps"]
        self.assertEqual(len(transitions), 2)
        self.assertAlmostEqual(transitions["grassBlades -> TileDeferred"]["net_ms_per_frame"], .075)
        self.assertAlmostEqual(transitions["grassClear -> grassBlades"]["slow_net_ms_per_frame"], .1)

    def test_gap_collection_rejects_incomplete_or_overlapping_windows(self):
        for before, after in (("900000 +1:", "790000 +1:"), ("end_compute", "missing")):
            self.trace.write_text(sample(0).replace(before, after, 1))
            with self.assertRaises(ValueError):
                analyze(self.trace, self.log, self.programs, 0, 1, gaps=True)

    def test_gap_collection_tracks_blit_after_render_pass(self):
        self.trace.write_text(sample(0).replace("6000000 +1:", "5100000 +1: start_blit_image\n"
                                               "5200000 +1: end_blit_image\n6000000 +1:"))
        rows, stats = analyze(self.trace, self.log, self.programs, 0, 1, gaps=True)
        self.assertAlmostEqual(rows[0]["cmd_gap_ms"], .5)
        self.assertIn("TileDeferred -> blit_image", stats["command_gaps"])

    def test_invalid_warmup_does_not_shift_gap_frames(self):
        self.trace.write_text(sample(0).replace("start_cmd_buffer", "missing") + sample(1))
        rows, _ = analyze(self.trace, self.log, self.programs, 1, 1, gaps=True)
        self.assertEqual(rows[0]["frame"], 2)

    def test_repeated_transitions_accumulate_and_missing_frames_count_as_zero(self):
        fill = "".join(f"{tick}000 +1: start_fill_buffer\n{tick+50}000 +1: end_fill_buffer\n"
                       for tick in (100, 200, 300))
        self.trace.write_text(sample(0).replace("600000 +1:", fill + "600000 +1:", 1) + sample(1))
        rows, stats = analyze(self.trace, self.log, self.programs, 0, 2, gaps=True)
        entry = stats["command_gaps"]["fill_buffer -> fill_buffer"]
        self.assertEqual(entry["count"], 2)
        self.assertAlmostEqual(entry["net_ms_per_frame"], .05)
        self.assertEqual(entry["slow_net_ms_per_frame"], 0)
        self.assertEqual(rows[0]["cmd_gap_count"], 5)

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.trace = Path(tmp.name) / "trace.txt"
        self.log = Path(tmp.name) / "frame.log"
        self.programs = {i: {"entry": name, "digest": str(i)}
                         for i, name in enumerate(COMPUTE + FRAGMENT)}
        self.log.write_text("frame_id=1 gpu_span_ms=5.0\npass_gpu 1 TileDeferred 4.4\n"
                            "frame_id=2 gpu_span_ms=5.5\npass_gpu 2 TileDeferred 4.3\n")

    def test_union_handles_nested_repeats_and_endpoints(self):
        overlap = switch_overlap([(30, 35), (0, 12), (5, 6), (9, 21), (30, 35), (35, 42)])
        self.assertEqual(overlap(-1, 43), 33)
        self.assertEqual(overlap(5, 31), 17)
        self.assertEqual(overlap(21, 30), 0)
        self.assertEqual(overlap(12, 12), 0)
        self.assertEqual(switch_overlap([])(1, 99), 0)
        with self.assertRaises(ValueError):
            overlap(10, 9)

    def test_switch_spans_grass_and_opaque(self):
        # 0.95 through 1.65 ms. One switch crosses five timeline windows.
        self.trace.write_text(sample(0, (18240, 31680)) + sample(1, (18240, 31680)))
        rows, stats = analyze(self.trace, self.log, self.programs, 0, 2)
        self.assertEqual(stats["observed_pairs"], 1)
        self.assertEqual([r["slow"] for r in rows], [0, 1])
        self.assertAlmostEqual(rows[0]["grassBlades_switch_ms"], .15)
        self.assertAlmostEqual(rows[0]["opaque_switch_ms"], .35)
        self.assertAlmostEqual(rows[0]["switch_min_ms"], .70)
        self.assertAlmostEqual(rows[0]["switch_max_ms"], .70)
        self.assertAlmostEqual(rows[0]["tile_boundary_ms"], .20)
        self.assertEqual(rows[1]["switch_min_ms"], 0)
        self.assertAlmostEqual(sum(rows[0][s + "_ms"] for s in SEGMENTS), 3.5)
        self.assertEqual(stats["slowest_5pct"]["gpu_ms"]["mean"], 5.5)

    def test_grass_before_opaque_in_mixed_route(self):
        # 1.6 to 2.7 ms crosses the first draw, the transition and the second draw.
        self.trace.write_text(sample(0, (30720, 51840), (4, 2, 3, 5)) + sample(1))
        rows, stats = analyze(self.trace, self.log, self.programs, 0, 2)
        first, last = rows
        self.assertEqual(stats["grass_first_frames"], 1)
        self.assertEqual([r["grass_first"] for r in rows], [1, 0])
        self.assertEqual(set(first), set(last))
        self.assertAlmostEqual(first["grassSurface_switch_ms"], .2)
        self.assertAlmostEqual(first["to_opaque_switch_ms"], .7)
        self.assertAlmostEqual(first["opaque_switch_ms"], .2)
        self.assertAlmostEqual(first["to_alpha_ms"], .3)
        self.assertEqual(first["to_grass_ms"], 0)
        self.assertAlmostEqual(last["to_grass_ms"], .3)
        self.assertEqual(last["to_opaque_ms"], 0)
        self.assertAlmostEqual(first["tile_switch_ms"], 1.1)

    def test_unrecognized_draw_order_is_not_treated_as_grass_first(self):
        self.trace.write_text(sample(0, order=(4, 3, 2, 5)))
        with self.assertRaisesRegex(ValueError, "matching SYSMEM"):
            analyze(self.trace, self.log, self.programs, 0, 1)

    def test_bad_warmup_is_skipped_but_offset_preserved(self):
        self.trace.write_text(sample(0).replace("cs_sha1=1", "cs_sha1=2") + sample(1))
        rows, _ = analyze(self.trace, self.log, self.programs, 1, 1)
        self.assertEqual(rows[0]["frame"], 2)
        with self.assertRaisesRegex(ValueError, "matching SYSMEM"):
            analyze(self.trace, self.log, self.programs, 0, 2)

    def test_bad_trace_or_frame_correlation(self):
        self.trace.write_text(sample(0).replace("p0Now=", "missing=") + sample(1))
        with self.assertRaisesRegex(ValueError, "clock markers"):
            analyze(self.trace, self.log, self.programs, 0, 1)
        for before, after in (("fs_sha1=5", "fs_sha1=2"), ("cs_sha1=0", "cs_sha1=1"),
                              ("900000 +1:", "1200000 +1:"), ("p0Now=", "missing="),
                              ("end_cmd_buffer", "missing"), ("tiledRender=false", "tiledRender=true")):
            with self.subTest(before=before):
                self.trace.write_text(sample(0).replace(before, after))
                with self.assertRaises(ValueError):
                    analyze(self.trace, self.log, self.programs, 0, 1)

        self.trace.write_text(sample(0))
        self.log.write_text("frame_id=1 gpu_span_ms=5.0\npass_gpu 1 TileDeferred 3.7\n")
        with self.assertRaisesRegex(ValueError, "timers disagree"):
            analyze(self.trace, self.log, self.programs, 0, 1)
