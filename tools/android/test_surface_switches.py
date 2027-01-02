import unittest

from surface_switches import app_windows, classify, match_switches, timestamped_switches


def sample(name, start=10, number=6, track=3):
    return [
        (start, 50, track, name),
        (start + 4, 2, track, "DrawLayer: com.opticks.turnip/activity"),
        (start + 10, 5, track, "flush"),
        (start + 12, 1, track, "Submit(sync=false)"),
        (start + 20, 1, track, "Trace RE Completion fence " + str(number)),
        (start + 30, 80, 99, "waiting for RE Completion " + str(number)),
    ]


class SurfaceTests(unittest.TestCase):
    def test_only_link_app_and_same_track_to_named_fence(self):
        rows = sample("drawLayersInternal for RegionSampling") + sample("drawLayersInternal", 150, 7)
        windows = app_windows(rows)
        self.assertEqual(windows, [(22, 120, "region"), (162, 260, "display")])
        rows[1] = (14, 2, 2, "DrawLayer: com.opticks.turnip/activity")
        self.assertEqual(app_windows(rows), windows[1:])
        rows[1] = (14, 2, 3, "DrawLayer: com.opticks.turnip.other/activity")
        self.assertEqual(app_windows(rows), windows[1:])

    def test_missing_or_duplicate_fences_do_not_match(self):
        rows = sample("drawLayersInternal")
        self.assertFalse(app_windows(rows[:-1]))
        self.assertFalse(app_windows(rows + [rows[-1]]))
        self.assertFalse(app_windows(rows[:3] + rows[4:]))
        self.assertFalse(app_windows(rows[:-1] + [(60, -1, 99, "waiting for RE Completion 6")]))

    def test_partial_ambiguous_and_guard(self):
        spans = [(20, 100, "region"), (75, 140, "display")]
        self.assertEqual(classify(22, 70, spans, 3), "unmatched")
        self.assertEqual(classify(23, 70, spans, 3), "region")
        self.assertEqual(classify(30, 105, spans, 0), "unmatched")
        self.assertEqual(classify(79, 98, spans, 0), "ambiguous")
        self.assertEqual(classify(102, 110, spans, 0), "display")

    def test_link_snapshot_to_exact_command_in_boot_time(self):
        rows = [{"frame": 1}, {"frame": 2}, {"frame": 3}]
        commands = [(10, 100), (120, 200), (220, 280)]
        epoch = dict(first=1, last=3, offset_ns=500, unanchored_frame_ids=[2], snapshot_rejected_frames=[])
        pairs = {(1, 23), (24, 80), (81, 101), (141, 160), (220, 280)}
        self.assertEqual(timestamped_switches(rows, commands, pairs, epoch, 510, 779),
                         [(1, 524, 580)])
        self.assertEqual(timestamped_switches(rows, commands, pairs, epoch, 535, 820),
                         [(3, 720, 780)])

    def test_offset_controls_and_unmatched(self):
        events = [(7, 10_000_000, 10_500_000), (11, 18_000_000, 18_500_000)]
        a = match_switches(events, [(9_000_000, 11_000_000, "region")], 50_000)
        self.assertEqual(a[0]["aligned"], "region")
        self.assertEqual(a[1]["aligned"], "unmatched")
        self.assertEqual(a[1]["minus8"], "region")
        self.assertEqual(a[0]["plus8"], "unmatched")


if __name__ == "__main__":
    unittest.main()
