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
        self.assertIsNone(row["gpu_start_phase_ms"])
        self.assertIsNone(row["present_interval_ms"])
        self.assertNotIn("wait_ms", row)
        self.assertEqual(read(DISPLAY + PACE.replace("127000000", "0"))[0]["slept"], 0)

    def test_real_display_phase_and_unstable_cadence(self):
        # The three actual intervals total 49.9 ms. Using 50 ms gives the wrong phase.
        displays = "".join(f"present_id={i} actual_ns={stamp}\n" for i, stamp in
                           enumerate((154_000_000, 170_600_000, 187_200_000, 203_900_000), 1))
        pace = "submit_phase 4 4 6200 157000000 160200000 160400000\n"

        def frame(log):
            rows = [dict(frame=4, phase=114, gpu_ms=13, switch_min_ms=.5)]
            commands = [(0, 0)] * 3 + [(72_000_000, 85_000_000)]
            return timeline(rows, commands, 100_000_000, log, events(4), [10_000_000])[0]

        row = frame(displays + pace)
        self.assertEqual(row["present_interval_ms"], 16.7)
        self.assertEqual(row["acquire_end_phase_ms"], 3)
        self.assertEqual(row["gpu_start_phase_ms"], 8)
        self.assertEqual(row["ready_phase_ms"], 3)
        self.assertEqual(row["target_phase_ms"], 6.2)
        self.assertEqual(row["wake_phase_ms"], 6.4)
        self.assertAlmostEqual(row["wake_phase_ms"] + row["wake_to_gpu_ms"], row["gpu_start_phase_ms"])
        self.assertIsNone(frame(displays + pace.replace("160200000", "0"))["target_phase_ms"])
        self.assertEqual(frame(displays)["gpu_start_phase_ms"], 8)
        late = "".join(f"present_id={i} actual_ns={stamp}\n" for i, stamp in
                       enumerate((164_000_000, 180_600_000, 197_200_000, 213_900_000), 1))
        self.assertEqual(frame(late)["gpu_start_phase_ms"], -2)
        for disrupted in (displays.replace("170600000", "0"), displays.replace("170600000", "171400000")):
            row = frame(disrupted + pace)
            self.assertIsNone(row["gpu_start_phase_ms"])
            self.assertIsNone(row["wake_phase_ms"])
            self.assertIsNone(row["target_phase_ms"])
            self.assertEqual(row["wake_to_gpu_ms"], 1.6)

    def test_ambiguous_or_missing_ids(self):
        for trace in (events(2)[:-1], events(2) + events(2), events(2) + events(3, tid=9)):
            with self.assertRaises(ValueError):
                read(slices=trace)
        for text in (DISPLAY * 2, DISPLAY + PACE * 2, DISPLAY + PACE.replace("2 2", "2 3"),
                     DISPLAY + PACE.replace("2 2", "3 3"), PACE):
            with self.assertRaises(ValueError):
                read(text)

    def test_async_blast_marker_is_not_another_wsi_producer(self):
        marker = events(3, tid=9)[-1]
        row, = read(slices=events(1) + events(2) + [marker])
        self.assertEqual(row["frame"], 2)
        with self.assertRaises(ValueError):
            read(slices=events(1) + events(2)[:-1] + [events(2, tid=9)[-1]])
        with self.assertRaises(ValueError):
            read(slices=events(2) + [events(2, tid=9)[-1]])
        with self.assertRaises(ValueError):
            read(slices=events(2) + events(3, tid=9)[-2:])

    def test_clock_alignment(self):
        for clocks in ((), (0, 6000), (0,), (20_000_000,)):
            with self.assertRaises(ValueError):
                read(clocks=clocks)
        with self.assertRaises(ValueError):
            read(DISPLAY.replace("162000000", "130000000"))
