import unittest

from surface_switches import (app_windows, classify, composition_windows, frame_markers,
                              match_switches, tail_controls, timestamped_switches)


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
    def test_tail_controls_match_once_and_keep_shifted_events_separate(self):
        # Two slow frames share a nearby control. One neighbor changes clock
        # and the next eligible control is outside the requested radius.
        rows = [dict(frame=i, phase=i / 60, gpu_ms=15 if i in (38, 40) else 13,
                     samples=3, command_mhz=800, command_min_mhz=799, command_max_mhz=801,
                     switch_min_ms={38: .6, 39: .1}.get(i, 0)) for i in range(1, 41)]
        rows[36].update(command_mhz=790, command_min_mhz=790, command_max_mhz=791)
        events = [
            dict(frame=38, duration_ms=.6, aligned="region", minus8="display", plus8="unmatched"),
            dict(frame=39, duration_ms=.1, aligned="display", minus8="unmatched", plus8="unmatched"),
        ]
        # Use at least three high values so the nearest-rank P95 is 15 ms.
        rows[0].update(gpu_ms=15, samples=1)
        rows[37]["phase"] += .001
        result = tail_controls(rows, events, 20)
        self.assertEqual((result["tails"], result["pairs"]), (3, [[38, 39]]))
        self.assertAlmostEqual(result["mean_delta_ms"]["gpu"], 2)
        self.assertAlmostEqual(result["mean_delta_ms"]["switch"], .5)
        self.assertAlmostEqual(result["mean_delta_ms"]["residual"], 1.5)
        self.assertAlmostEqual(result["mean_delta_ms"]["region"], .6)
        self.assertAlmostEqual(result["mean_delta_ms"]["display"], -.1)
        self.assertEqual(result["mean_delta_ms"]["region_minus8"], 0)
        self.assertEqual(result["mean_delta_ms"]["region_plus8"], 0)
        self.assertEqual(result["region_hits"], [1, 0])
        self.assertFalse(tail_controls(rows, events, 1)["mean_delta_ms"])
        with self.assertRaisesRegex(ValueError, "switch"):
            tail_controls(rows, events[:-1], 20)
        for invalid in (0, -1, float("inf"), float("nan")):
            with self.assertRaises(ValueError):
                tail_controls(rows, events, invalid)

    def test_tail_controls_keep_frames_without_counter_or_switch_hits(self):
        rows = [dict(frame=i, phase=i / 60, gpu_ms=14 if i == 10 else 12,
                     samples=2, command_mhz=800, command_min_mhz=799, command_max_mhz=801,
                     switch_min_ms=0) for i in range(1, 13)]
        result = tail_controls(rows, [], 25)
        self.assertEqual(len(result["pairs"]), 1)
        self.assertEqual(result["region_hits"], [0, 0])
        self.assertEqual(result["mean_delta_ms"]["residual"], 2)
        self.assertFalse(tail_controls(rows[:7], [], 25)["pairs"])

    def test_scene_markers_supersede_static_decor(self):
        view = "SurfaceView[com.opticks.turnip/com.opticks.playback.PlaybackActivity](BLAST)#8"
        root = "com.opticks.turnip/com.opticks.playback.PlaybackActivity#6"
        events = [(4, 0, 1, "Layername: " + root), (5, 0, 1, "Layername: " + root)]
        self.assertEqual(frame_markers(events), [4, 5])
        events.append((6, 0, 1, "Layername: " + view))
        self.assertEqual(frame_markers(events), [6])
        events.append((8, 0, 1, "Layername: " + view.replace("turnip/", "turnip.other/")))
        self.assertEqual(frame_markers(events), [6])

    def test_decor_sampling_is_separate_from_drawing_the_scene(self):
        rows = sample("drawLayersInternal for RegionSampling") + sample("drawLayersInternal", 150, 7)
        child = "DrawLayer: SurfaceView[com.opticks.turnip/com.opticks.playback.PlaybackActivity](BLAST)#8"
        rows[7] = (154, 2, 3, child)
        self.assertEqual(composition_windows(rows),
                         [(22, 120, "region", "window"), (162, 260, "display", "surface")])
        rows.insert(8, (155, 2, 3, "DrawLayer: com.opticks.turnip/activity"))
        self.assertEqual(composition_windows(rows)[1], (162, 260, "display", "both"))
        self.assertEqual(app_windows(rows), [(22, 120, "region"), (162, 260, "display")])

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
