"""Join opt-in Android CPU timing boundaries to the same frame's display and GPU times."""
import csv
import math
import re

from wsi_timing import display_anchor

STAGES = ("before_acquire", "acquire", "after_acquire", "pacing", "submit", "after_submit", "present")


def _unique(records, label):
    result = {}
    for frame, data in records:
        if frame in result:
            raise ValueError(f"Duplicate {label} at frame {frame}")
        result[frame] = data
    return result


def samples(text, first, last, phase_us):
    if first < 1 or first > last:
        raise ValueError("Invalid CPU timing range")

    def records(prefix):
        for line in text.splitlines():
            if line.startswith(prefix + " "):
                frame, *data = map(int, line.split()[1:])
                yield frame, data

    cpu = _unique(records("cpu_wsi"), "CPU timings")
    pace = _unique(records("submit_phase"), "submit timing")
    gpu = _unique(((int(i), float(ms)) for i, ms in
                   re.findall(r"\bframe_id=(\d+) gpu_span_ms=([\d.]+)", text)), "GPU time")
    display = _unique(((int(i), int(ts)) for i, ts in
                       re.findall(r"\bpresent_id=(\d+) actual_ns=(\d+)", text) if int(ts)), "display")
    if bool(phase_us) != bool(pace):
        raise ValueError("Unexpected submit timing mode")
    rows = []
    previous = None
    for i in range(first, last + 1):
        data = cpu.get(i, [])
        if (len(data) != 17 or data[0] != i or i not in display or i - 1 not in display
                or display[i] <= display[i - 1] or not math.isfinite(gpu.get(i, 0)) or gpu.get(i, 0) <= 0):
            raise ValueError(f"Incomplete CPU, GPU or display data at frame {i}")
        wall, thread = data[1::2], data[2::2]
        if (min(wall + thread) <= 0 or wall != sorted(wall) or thread != sorted(thread)
                or wall[-1] > display[i] or
                (previous and (previous[0] > wall[0] or previous[1] > thread[0]))):
            raise ValueError(f"Invalid CPU clocks at frame {i}")
        row = dict(frame=i, gpu_ms=gpu[i], present_interval_ms=(display[i] - display[i - 1]) / 1e6,
                   between_ms=(wall[0] - previous[0]) / 1e6 if previous else None,
                   between_cpu_ms=(thread[0] - previous[1]) / 1e6 if previous else None)
        for j, stage in enumerate(STAGES):
            row[stage + "_ms"] = (wall[j + 1] - wall[j]) / 1e6
            row[stage + "_cpu_ms"] = (thread[j + 1] - thread[j]) / 1e6
        previous = wall[-1], thread[-1]
        anchor = display_anchor(display, i)
        for name, stamp in zip(("acquire", "acquired", "ready", "submit", "submitted", "present", "presented"),
                               wall[1:], strict=True):
            row[name + "_phase_ms"] = (stamp - anchor) / 1e6 if anchor is not None else None
        row.update(slept=0, overshoot_ms=None)
        if phase_us:
            if i not in pace:
                raise ValueError(f"No submit phase for frame {i}")
            present, phase, before, goal, after = pace[i]
            if (present != i or phase != phase_us or not wall[3] <= before <= after <= wall[4]
                    or (goal and not before < goal <= after)):
                raise ValueError(f"Invalid pacing boundaries at frame {i}")
            if goal:
                row.update(slept=1, overshoot_ms=(after - goal) / 1e6)
        rows.append(row)
    return rows


def export(folder, last, phase_us):
    rows = samples((folder / "frame.log").read_text(encoding="utf8"), 121, last, phase_us)
    with (folder / "cpu_wsi.csv").open("w", encoding="utf8", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
