import unittest

from wsi_timing import timeline


def events(frame, tid=7):
    base = 100_000_000 + frame * 16_000_000
    return [
        dict(ts=base + start * 1_000_000, dur=duration * 1_000_000, name=label, utid=tid)
        for start, duration, label in [
            (0, 3, "AcquireNextImageKHR"),
            (1, 2, "dequeueBuffer - VRI[NativeActivity]#0"),
            (7, 2, "QueuePresentKHR"),
            (8, 1, f"acquireNextBufferLocked - VRI[NativeActivity]#0(f:0,a:2)frame={frame}"),
        ]
    ]


DISPLAY = "present_id=2 actual_ns=162000000\n"
PACE = "submit_phase 2 2 8100 126000000 127000000 128000000\n"


def read(text=DISPLAY + PACE, slices=None, clocks=(10_000_000,)):
    rows = [dict(frame=2, phase=104.1, gpu_ms=13, switch_min_ms=.5)]
    commands = [(0, 0), (38_000_000, 51_000_000)]
    return timeline(rows, commands, 100_000_000, text, events(1) + events(2) if slices is None else slices, clocks)


class TimingTests(unittest.TestCase):
    def test_intervals_are_nested_not_additive(self):
        row, = read()
        self.assertEqual(row["previous_queue_to_acquire_ms"], 7)
        self.assertEqual((row["acquire_ms"], row["dequeue_ms"], row["queue_ms"]), (3, 2, 2))
        self.assertEqual((row["wait_ms"], row["wake_to_gpu_ms"], row["wake_to_display_ms"]), (2, 0, 34))
        self.assertEqual((row["gpu_end_to_display_ms"], row["slept"]), (21, 1))

    def test_unpaced_and_partial_trace(self):
        row, = read(DISPLAY, events(2))
        self.assertIsNone(row["previous_queue_to_acquire_ms"])
        self.assertNotIn("wait_ms", row)
        self.assertEqual(read(DISPLAY + PACE.replace("127000000", "0"))[0]["slept"], 0)

    def test_ambiguous_or_missing_ids(self):
        for trace in (events(2)[:-1], events(2) + events(2), events(2) + events(3, tid=9)):
            with self.assertRaises(ValueError):
                read(slices=trace)
        for text in (DISPLAY * 2, DISPLAY + PACE * 2, DISPLAY + PACE.replace("2 2", "2 3"),
                     DISPLAY + PACE.replace("2 2", "3 3"), PACE):
            with self.assertRaises(ValueError):
                read(text)

    def test_clock_alignment(self):
        for clocks in ((), (0, 6000), (0,), (20_000_000,)):
            with self.assertRaises(ValueError):
                read(clocks=clocks)
        with self.assertRaises(ValueError):
            read(DISPLAY.replace("162000000", "130000000"))
