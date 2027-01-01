import tempfile
import unittest
from pathlib import Path

from turnip_packets import FIELDS, PASSES, SLOTS, analyze, decode


def record(wfi):
    groups = []
    for slot in SLOTS:
        inside = int(slot != "outer")
        counts = dict(begin=inside, end=inside, wfi=wfi, stamp=inside, flush=1)
        groups.append(".".join(str(counts.get(k, 0)) for k in FIELDS))
    return "p13data=" + "/".join(groups) + "/"


def scene(gpu, args):
    return ("0 +0: start_cmd_buffer\n"
            "500 +500: start_render_pass attachment_count=6,\n"
            "700 +200: end_render_pass\n"
            f"{gpu * 1000000 + 20000} +0: end_cmd_buffer {args}, renderpasses=1\n")


def frame(fid, ms):
    return (f"frame_id={fid} gpu_span_ms={ms}\n" +
            "".join(f"pass_gpu\t{fid}\t{name}\t0.1\n" for name in PASSES))


class TestPackets(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.trace = ("0 +0: start_cmd_buffer\n500 +0: end_cmd_buffer\n" +
                      scene(3, "") + scene(8, record(3)) + scene(7, record(5)))
        self.log = "frame_id=1 gpu_span_ms=3\n" + frame(2, 8) + frame(3, 7)

    def read(self, trace, log):
        (self.folder / "trace.txt").write_text(trace, encoding="utf8")
        (self.folder / "frame.log").write_text(log, encoding="utf8")
        return analyze(self.folder, 1, 2)

    def test_skip_setup_and_partial_warmup_rank_by_frame_time(self):
        rows, scopes, data = self.read(self.trace, self.log)
        self.assertEqual([(r["frame"], r["wfi"], r["slow"]) for r in rows],
                         [(2, 54, 1), (3, 90, 0)])
        self.assertEqual(scopes[17]["other"], 2)
        self.assertIsNone(scopes[17]["pass_ms"])
        self.assertEqual(data["scopes"]["TileDeferred"]["slow"]["wfi"]["mean"], 3)
        self.assertEqual(data["packets"]["all"]["wfi"]["mean"], 72)

    def test_reject_malformed_packet(self):
        valid = record(3)
        for args in (valid[:-1], valid + " " + valid, record(1),
                     valid.replace("=1.1.", "=0.0."), valid.replace("=1.", "=x."),
                     valid.replace("=1.", "=1.1."), valid + "0/"):
            with self.subTest(args=args[:20]), self.assertRaises(ValueError):
                decode(args)

    def test_reject_lost_or_ambiguous_frame(self):
        for trace in (self.trace.replace(record(3), "") + scene(8, record(5)),
                      self.trace.replace(scene(8, record(3)), ""),
                      self.trace.replace("700 +200", "600 +0: start_render_pass attachment_count=6,\n700 +200"),
                      self.trace.replace("8020000", "7020000")):
            with self.assertRaises(ValueError):
                self.read(trace, self.log)

    def test_reject_bad_clock_and_pass_log(self):
        for log in (self.log + frame(2, 8), self.log.replace("Culling\t", "Unknown\t"),
                    self.log.replace("gpu_span_ms=8", "gpu_span_ms=6"),
                    self.log + "pass_gpu\t3\tPresent\t0.1\n"):
            with self.assertRaises(ValueError):
                self.read(self.trace, log)
