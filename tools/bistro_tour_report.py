"""Summarize real iOS presentations for the cinematic Bistro tour.

Use the raw CSV from HMobileSoak. No interpolation, trimming of playback
outliers, or reassignment of delayed GPU profiles to the current frame.
"""

import argparse
import csv
import math
from pathlib import Path

import numpy as np

FIELDS = (
    'present_s',
    'animation_s',
    'playback',
    'issued',
    'profile_frame',
    'gpu_span_ms',
    'tile_gpu_ms',
    'ddgi_gpu_ms',
    'rt_gpu_ms',
    'final_gpu_ms',
    'csm_gpu_ms',
    'record_ms',
    'thermal',
    'dropped_total',
    'footprint_mib',
    'lifetime_peak_mib',
)
QUALITY = {
    'render_width': 1280,
    'render_height': 720,
    'display_width': 1920,
    'display_height': 1080,
    'dynamic': 0,
    'tile': 1,
    'metalfx_written': 1,
    'probe_trace': 1,
    'probe_budget': 32,
    'multi_bounce': 1,
    'skinned_actor': 1,
    'compact_scene': 0,
    'production_lighting': 1,
    'rt_encoded': 1,
}


def read(path):
    with path.open(newline='') as f:
        reader = csv.reader(f)
        header = next(reader)
        fields = [*FIELDS, *QUALITY]
        indices = [header.index(name) for name in fields]
        values = np.asarray([[float(row[i]) for i in indices] for row in reader])
    if values.size == 0 or not np.isfinite(values).all():
        raise ValueError('Empty or non-finite log')
    data = dict(zip(fields, values.T))
    if np.any(np.diff(data['present_s']) <= 0) or np.any(np.diff(data['playback']) < 0):
        raise ValueError('Non-monotonic presentations or invalid playback boundary')
    return data


def summarize(label, dt):
    if not dt.size:
        return
    n = max(1, math.ceil(0.01 * len(dt)))
    low = 1000 / np.partition(dt, -n)[-n:].mean()
    print(
        f'{label:16} {dt.sum() / 1000:9.3f} s  {1000 / dt.mean():8.4f} FPS  '
        f'1% low {low:6.2f}  peak {dt.max():6.3f} ms  '
        f'>21 ms {np.count_nonzero(dt > 21):5}  >33.34 ms {np.count_nonzero(dt > 33.34):4}'
    )


def report_ddgi(raw, ids, issued, sim, dt, threshold):
    # The profiler returns a retired slot. Match its submission, never the
    # camera pose of the row carrying the readback. Count each late interval
    # once even when several spikes precede the same presentation.
    spikes = ids[raw['ddgi_gpu_ms'][ids] > threshold]
    frames = raw['profile_frame'][spikes]
    late = issued[1:][dt > 21]
    pos = np.searchsorted(frames, late, side='right')
    nearby = 0
    if len(frames):
        nearby = np.count_nonzero(late[pos > 0] - frames[pos[pos > 0] - 1] <= 3)
    print(f'DDGI >{threshold:g} ms on {len(frames)}/{len(ids)} profiled submissions. '
          f'{nearby}/{len(late)} late intervals ended 0–3 submissions after a spike.')
    for k in np.argsort(-raw['ddgi_gpu_ms'][spikes])[:10]:
        row = spikes[k]
        i = np.searchsorted(issued, frames[k])
        print(f'  frame {issued[i]:.0f}  pose {sim[i]:.3f} s  '
              f'DDGI {raw["ddgi_gpu_ms"][row]:.3f} ms  GPU {raw["gpu_span_ms"][row]:.3f} ms')


def report(path, period, offset=0, ddgi_threshold=None):
    raw = read(path)
    play = raw['playback'] == 1
    if play.sum() < 2:
        raise ValueError('Insufficient playback data')
    summarize('incl. startup', np.diff(raw['present_s']) * 1000)
    summarize('startup', np.diff(raw['present_s'][~play]) * 1000)
    d = {key: value[play] for key, value in raw.items()}
    t = d['present_s'] - d['present_s'][0]
    dt = np.diff(t) * 1000
    sim = d['animation_s'] + offset % period
    summarize('playback', dt)
    if t[-1] >= 600:
        summarize('last 10 min', dt[t[1:] > t[-1] - 600])
    print(
        f'Playback intervals {dt.size}, drops during playback '
        f'{d["dropped_total"][-1] - d["dropped_total"][0]:.0f}, '
        f'including startup {raw["dropped_total"][-1]:.0f}'
    )
    print(
        f'Playback footprint peak {d["footprint_mib"].max():.1f} MiB, '
        f'process lifetime peak {raw["lifetime_peak_mib"].max():.1f} MiB'
    )
    for window in (60, 600, 3600):
        if len(t) <= window:
            continue
        span = t[window:] - t[:-window]
        k = span.argmax()
        print(f'Worst {window} intervals {window / span[k]:.4f} FPS at {t[k]:.3f} s')
    for level in np.unique(d['thermal']):
        mask = d['thermal'] == level
        print(f'Thermal {level:.0f} first at {t[mask][0]:.2f} s, {dt[mask[1:]].sum() / 1000:.2f} s total')
    print('GPU samples aligned to playback submissions, median / p95 / p99 / max (ms)')
    ids = np.flatnonzero(np.isin(raw['profile_frame'], d['issued']) & (raw['gpu_span_ms'] > 0))
    _, unique = np.unique(raw['profile_frame'][ids], return_index=True)
    ids = ids[unique]
    print(f'Coverage {len(ids)}/{play.sum()}')
    if len(ids):
        for name in FIELDS:
            if name.endswith('_gpu_ms') or name == 'gpu_span_ms':
                print(f'{name:16}', np.percentile(raw[name][ids], [50, 95, 99, 100]).round(3))
        if ddgi_threshold is not None:
            report_ddgi(raw, ids, d['issued'], sim, dt, ddgi_threshold)
    print(f'Camera time {sim[0]:.4f} to {sim[-1]:.4f} s, largest step {np.diff(sim).max() * 1000:.3f} ms')
    # Use the midpoint of each presentation interval, so a boundary interval
    # is counted once, even if the camera falls behind the presentation clock.
    mid = (sim[1:] + sim[:-1]) * 0.5
    laps = np.floor(mid / period).astype(int)
    for lap in np.unique(laps):
        summarize(f'lap {lap + 1}', dt[laps == lap])
    for boundary in np.arange(period, sim[-1] + 1.0e-6, period):
        summarize(f'wrap {boundary:.0f} +/-1s', dt[np.abs(mid - boundary) < 1])
    for start in range(0, period, 30):
        summarize(
            f'pose {start:3d}-{min(period, start + 30):3d}',
            dt[(mid % period >= start) & (mid % period < start + 30)],
        )
    missing = {k: int((d[k] != v).sum()) for k, v in QUALITY.items() if np.any(d[k] != v)}
    print('Mismatched playback frames by quality flag', missing)
    print('Full 3600 s of playback', bool(t[-1] >= 3600))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('csv', type=Path)
    parser.add_argument('--period', type=int, default=360, help='Camera loop duration in seconds')
    parser.add_argument('--tour-at', type=int, default=0, help='Match the start second passed to the app')
    parser.add_argument('--ddgi-spikes-ms', type=float, help='Report DDGI spikes and nearby presentation intervals above 21 ms')
    args = parser.parse_args()
    if args.period <= 0:
        parser.error('period must be positive')
    if not 0 <= args.tour_at < 3600:
        parser.error('tour offset must be between 0 and 3599')
    if args.ddgi_spikes_ms is not None and not 0 < args.ddgi_spikes_ms < math.inf:
        parser.error('DDGI threshold must be finite and positive')
    report(args.csv, args.period, args.tour_at, args.ddgi_spikes_ms)
