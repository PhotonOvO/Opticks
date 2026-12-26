"""Run a fixed-camera HybridRT ablation on Sponza with a PT reference."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess

import numpy as np

from frontier_preview import pixels, difference


def capture(args, name, *settings):
    out = args.output / name
    cmd = [args.viewer, args.scene, '--scene-camera', 'pipeline=Frontier', 'pt_sky=0.3',
           '--output', out.with_suffix('.png'), '--hdr', out.with_suffix('.pfm'), *settings]
    with out.with_suffix('.log').open('w') as log:
        subprocess.run(cmd, check=True, env=dict(os.environ, MGIP_FRONTIER_STATS='1'),
                       stdout=log, stderr=subprocess.STDOUT)
    image = pixels(out.with_suffix('.pfm'))
    if not np.isfinite(image).all() or image.max() <= 0:
        raise ValueError(f'{name} invalid HDR')
    return image, out.with_suffix('.log').read_text()


def measure(log):
    counters, timings = [], []
    for line in log.splitlines():
        if ' cache_hits=' in line:
            counters.append(dict(re.findall(r'(\w+)=(\d+)', line)))
        if ' gpu_ms ' in line:
            timings.append(sum(map(float, re.findall(r'=(\d+\.\d+)', line)[:3])))
    # Exclude startup and initial temporal convergence. Readback lags submission.
    frames = counters[5:]
    if len(frames) < 5 or len(timings) < 10:
        raise ValueError('Insufficient GPU samples')
    def total(key):
        return sum(int(frame[key]) for frame in frames)
    return dict(secondary_rays=(total('diffuse') + total('spec')) / len(frames),
                cache_reuse=total('cache_hits') / max(1, total('cache_queries')),
                reduced=total('reduced') / len(frames),
                lighting_ms_median=float(np.median(timings[5:])),
                lighting_ms_p95=float(np.percentile(timings[5:], 95)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('viewer', type=Path)
    parser.add_argument('scene', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    pt, _ = capture(args, 'reference', 'frontier_mode=PathTracing', 'pt_samples=64', 'pt_bounces=4')
    rows = {}
    for name, opts in [('fixed', []), ('cache_only', ['rt_cache=1']),
                       ('adaptive_unqueued', ['rt_adaptive=1', 'rt_compact=0']),
                       ('adaptive_only', ['rt_adaptive=1']),
                       ('combined', ['rt_motion=1', 'rt_cache=1', 'rt_adaptive=1'])]:
        frame, log = capture(args, name, 'frontier_mode=HybridRT', 'tvb2=1', 'rt_bounces=3',
                             'rt_frames=24', 'rt_samples=3', *opts)
        rows[name] = dict(**measure(log), hdr_vs_pt=difference(pt, frame))
        print(name, rows[name], flush=True)
    # The two dispatch orders must trace the same random paths. Exclude
    # the cache (its first writer varies) and the temporal denoiser.
    noisy = ['frontier_mode=HybridRT', 'rt_view=Noisy', 'tvb2=1', 'rt_adaptive=1',
             'rt_samples=3', 'rt_bounces=3', 'rt_frames=8']
    regular, _ = capture(args, 'noisy_regular', *noisy, 'rt_compact=0')
    queued, _ = capture(args, 'noisy_queued', *noisy, 'rt_compact=1')
    if not np.array_equal(regular, queued):
        raise ValueError(f'Queue changed raw lighting: {difference(regular, queued)}')
    (args.output / 'results.json').write_text(json.dumps(rows, indent=2) + '\n')
    if rows['cache_only']['cache_reuse'] <= 0 or rows['fixed']['cache_reuse'] != 0:
        raise ValueError('Expected cache reuse only when enabled')
    if rows['adaptive_only']['secondary_rays'] >= rows['fixed']['secondary_rays']:
        raise ValueError('Expected fewer rays after convergence')


if __name__ == '__main__':
    main()
