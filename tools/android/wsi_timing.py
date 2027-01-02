"""Relate Android playback WSI slices to the same Turnip commands and display IDs."""
import csv
import re
import statistics
from collections import defaultdict

# NativeActivity uses a single BLAST producer. The producer frame number must also
# be the app present ID. Do not infer a time shift when either sequence restarts.
MARKER = re.compile(r"acquireNextBufferLocked - VRI\[NativeActivity\].*frame=(\d+)$")


def producer_frames(slices):
    threads = defaultdict(list)
    producers = set()
    marker_ids = set()
    wsi_threads = set()
    for row in slices:
        start, duration = int(row["ts"]), int(row["dur"])
        name, tid = row["name"], row["utid"]
        threads[tid].append((start, start + duration, name))
        if name in ("AcquireNextImageKHR", "QueuePresentKHR"):
            wsi_threads.add(tid)
        if marker := MARKER.fullmatch(name):
            frame = int(marker[1])
            if frame in marker_ids:
                raise ValueError("Duplicate producer frame ID")
            marker_ids.add(frame)
            producers.add(tid)
    # BLAST can acquire a queued buffer asynchronously on a helper thread.
    # Never assign that marker to a nearby present on the Vulkan thread.
    producers.intersection_update(wsi_threads)
    if len(producers) != 1:
        raise ValueError("Expected one NativeActivity producer thread")
    frames = {}
    acquire = dequeue = present = None
    for a, b, name in threads[producers.pop()]:
        if name == "AcquireNextImageKHR":
            acquire, dequeue, present = (a, b), None, None
        elif name.startswith("dequeueBuffer - VRI[NativeActivity]") and acquire:
            if acquire[0] <= a < b <= acquire[1]:
                dequeue = (a, b)
        elif name == "QueuePresentKHR":
            present = (a, b)
        elif (marker := MARKER.fullmatch(name)) and present and present[0] <= a < b <= present[1]:
            frame = int(marker[1])
            if acquire and dequeue and acquire[1] <= present[0]:
                frames[frame] = (acquire, dequeue, present)
            acquire = dequeue = None
    return frames


def display_anchor(actual, frame):
    """Match the player's three-refresh lead using measured 60 Hz display timestamps."""
    for i in range(frame - 2, frame + 1):
        if i not in actual or i - 1 not in actual:
            return None
        if not 16_200_000 <= actual[i] - actual[i - 1] <= 17_100_000:
            return None
    return actual[frame - 3]


def timeline(rows, commands, offset, text, slices, deltas):
    if not deltas or max(deltas) - min(deltas) > 5_000:
        raise ValueError("Need stable Perfetto MONOTONIC to BOOTTIME offsets")
    delta = round(statistics.median(deltas))
    cpu = producer_frames(slices)
    actual = {}
    for index, ns in re.findall(r"present_id=(\d+) actual_ns=(\d+)", text):
        if int(ns):
            if int(index) in actual:
                raise ValueError("Duplicate display ID")
            actual[int(index)] = int(ns) + delta
    pacing = {}
    for line in text.splitlines():
        if line.startswith("submit_phase "):
            frame, present, phase, before, target, after = map(int, line.split()[1:])
            if frame in pacing or after < before or (target and not before < target <= after):
                raise ValueError("Invalid submission timing")
            pacing[frame] = present, phase, before + delta, target + delta if target else None, after + delta
    result = []
    for row in rows:
        i = row["frame"]
        if i not in cpu or i not in actual:
            continue
        acquire, dequeue, queue = cpu[i]
        start, end = (n + offset for n in commands[i - 1])
        if not acquire[1] <= start < end <= actual[i] or queue[1] > actual[i]:
            raise ValueError(f"Producer and GPU clocks disagree at frame {i}")
        gap = (acquire[0] - cpu[i - 1][2][1]) / 1e6 if i - 1 in cpu else None
        if gap is not None and gap < 0:
            raise ValueError("Producer IDs are out of order")
        anchor = display_anchor(actual, i)

        def relative_ms(stamp):
            return (stamp - anchor) / 1e6 if anchor is not None and stamp is not None else None

        item = dict(frame=i, phase=row["phase"], gpu_ms=row["gpu_ms"], switch_ms=row["switch_min_ms"],
                    previous_queue_to_acquire_ms=gap, acquire_ms=(acquire[1] - acquire[0]) / 1e6,
                    dequeue_ms=(dequeue[1] - dequeue[0]) / 1e6, queue_ms=(queue[1] - queue[0]) / 1e6,
                    present_interval_ms=(actual[i] - actual[i - 1]) / 1e6 if i - 1 in actual else None,
                    acquire_end_phase_ms=relative_ms(acquire[1]), gpu_start_phase_ms=relative_ms(start),
                    gpu_end_to_display_ms=(actual[i] - end) / 1e6)
        if pacing:
            if i not in pacing:
                raise ValueError(f"Missing submission timing at frame {i}")
            present, phase, before, target, after = pacing[i]
            if present != i or not acquire[1] <= before <= after <= min(queue[0], start):
                raise ValueError(f"Presentation ID or CPU timestamps disagree at frame {i}")
            item.update(phase_us=phase, slept=int(target is not None), wait_ms=(after - before) / 1e6,
                        ready_phase_ms=relative_ms(before), target_phase_ms=relative_ms(target),
                        wake_phase_ms=relative_ms(after),
                        wake_to_gpu_ms=(start - after) / 1e6, wake_to_display_ms=(actual[i] - after) / 1e6)
        result.append(item)
    if not result:
        raise ValueError("No overlapping producer, display and GPU records")
    return result


def export(path, rows, commands, offset, text, query):
    slices = query("""
        SELECT s.ts, s.dur, s.name, t.utid FROM slice s JOIN thread_track t ON s.track_id=t.id
        WHERE s.dur>0 AND (s.name IN ('AcquireNextImageKHR','QueuePresentKHR')
              OR s.name GLOB 'acquireNextBufferLocked*frame=*' OR s.name GLOB 'dequeueBuffer - VRI*')
        ORDER BY s.ts,s.id""")
    clocks = query("SELECT ts-clock_value AS delta FROM clock_snapshot WHERE clock_id=3")
    records = timeline(rows, commands, offset, text, slices, [int(c["delta"]) for c in clocks])
    with path.open("w", encoding="utf8", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(records[0]))
        writer.writeheader()
        writer.writerows(records)
    return len(records)
