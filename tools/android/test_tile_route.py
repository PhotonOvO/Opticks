import tempfile
import unittest
from pathlib import Path

from opaque_probe import switch_overlap
from tile_route import COMPUTE, FRAGMENT, SEGMENTS, analyze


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
