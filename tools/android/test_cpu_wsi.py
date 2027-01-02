import unittest

from cpu_wsi import samples


def log():
    result = [f"present_id={i} actual_ns={100_000_000 + i * 16_666_667}" for i in range(1, 6)]
    for i in (4, 5):
        base = 100_000_000 + (i - 4) * 16_666_667
        clocks = [(0, 0), (2, 1), (7, 1), (8, 2), (11, 2), (12, 3), (13, 4), (14, 4)]
        marks = " ".join(f"{base + w * 1_000_000} {base + c * 1_000_000}" for w, c in clocks)
        result.extend([f"cpu_wsi {i} {i} {marks}", f"frame_id={i} gpu_span_ms=12.25",
                       f"submit_phase {i} {i} 6200 {base+8_000_000} {base+9_000_000} {base+10_500_000}"])
    return "\n".join(result)


class CpuWsiTests(unittest.TestCase):
    def test_split_and_phase(self):
        first, second = samples(log(), 4, 5, 6200)
        self.assertEqual(first["acquire_ms"], 5)
        self.assertEqual(first["acquire_cpu_ms"], 0)
        self.assertEqual(first["submit_cpu_ms"], 1)
        self.assertEqual(first["gpu_ms"], 12.25)
        self.assertEqual(first["pacing_ms"], 3)
        self.assertEqual(first["overshoot_ms"], 1.5)
        self.assertAlmostEqual(first["ready_phase_ms"], -8.666667)
        self.assertAlmostEqual(second["between_ms"], 2.666667)
        self.assertIsNone(first["between_ms"])
        self.assertEqual(first["present_ms"], 1)
        self.assertAlmostEqual(first["present_interval_ms"], 16.666667)

    def test_immediate_and_unstable(self):
        direct = "\n".join(s for s in log().splitlines() if not s.startswith("submit_phase"))
        first, second = samples(direct.replace("present_id=1 ", "old=1 "), 4, 5, 0)
        self.assertIsNone(first["acquire_phase_ms"])
        self.assertIsNone(second["overshoot_ms"])
        self.assertEqual(second["slept"], 0)
        self.assertIsNotNone(second["ready_phase_ms"])
        self.assertIsNone(samples(log().replace("109000000", "0"), 4, 5, 6200)[0]["overshoot_ms"])

    def test_missing_ambiguous_or_mismatched(self):
        for old, new in [("cpu_wsi 4", "old 4"), ("cpu_wsi 4 4", "cpu_wsi 4 3"),
                         ("6200", "6100"), ("108000000 109000000", "107000000 109000000"),
                         ("109000000", "112000000"), ("102000000 101000000", "98000000 97000000"),
                         ("107000000 101000000", "107000000 98000000"), ("frame_id=4", "frame_id=3"),
                         ("submit_phase 5", "other 5"), ("present_id=5 ", "old=5 ")]:
            with self.subTest(old=old), self.assertRaises(ValueError):
                samples(log().replace(old, new), 4, 5, 6200)
        with self.assertRaises(ValueError):
            samples(log() + "\n" + log(), 4, 5, 6200)
        with self.assertRaises(ValueError):
            samples(log(), 4, 5, 0)
