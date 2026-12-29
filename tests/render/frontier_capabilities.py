"""Exercise Frontier lighting and scene virtualization on a lit multi-material glTF with a scene camera."""
import argparse
import json
import os
import re
import tempfile
import subprocess
from pathlib import Path

import numpy as np

from frontier_preview import assets, difference, pixels
from frontier_scheduling import capture, measure


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('viewer', type=Path)
    parser.add_argument('scene', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--reference', type=Path, help='D3D12 capture directory')
    args = parser.parse_args()
    if args.reference and args.reference.resolve() == args.output.resolve():
        parser.error('Reference and capture directories must differ')
    args.output.mkdir(parents=True, exist_ok=True)
    os.environ['MGIP_STRICT_HDR'] = '1'
    report = {}
    inputs = assets(args.scene)
    if args.reference:
        require(inputs == json.loads((args.reference / 'inputs.json').read_text()), 'different input assets')
    (args.output / 'inputs.json').write_text(json.dumps(inputs, indent=2))

    def compare(name, image, row):
        if not args.reference:
            return
        src = args.reference
        info = name + '.pfm.json'
        a = json.loads((args.output / info).read_text())
        b = json.loads((src / info).read_text())
        require(a['backend'] == 'metal' and b['backend'] == 'd3d12', name + ' unexpected backend')
        for key in ('view_column_major', 'projection_column_major'):
            require(np.allclose(a[key], b[key], rtol=0, atol=1e-6), name + ' mismatched ' + key)
        keys = ('camera', 'channel', 'mode', 'color_space', 'max_bounces', 'width', 'height',
                'environment_intensity', 'environment_yaw_degrees', 'materials', 'primitives',
                'textures', 'cycles_lights', 'denoised')
        keys += ('vg_lod_px', 'vg_rt_px', 'vt_mb', 'vt_pages', 'vt_resident', 'vt_virtual',
                 'texture_bytes', 'resident_base_triangles', 'lod_bytes', 'aov')
        if a['mode'] == 'HybridRT':
            keys += ('rt_frames', 'rays_per_lobe', 'ray_bias', 'ray_distance', 'compact', 'restir',
                     'tvb2_active', 'vb_materials', 'rt_upscale', 'rt_adaptive', 'rt_cache',
                     'rt_motion', 'rt_seed', 'rt_guiding', 'rt_wavefront', 'rt_light_tree', 'rt_reuse', 'rt_resolution_ms', 'rt_frame_ms', 'rt_budget_ms')
        else:
            keys += ('seed', 'samples_per_dispatch', 'target_spp')
        for key in keys:
            require(a[key] == b[key], name + ' mismatched ' + key)
        if a.get('rt_resolution_ms') or a.get('rt_frame_ms'):
            row['comparison_skipped'] = 'GPU-dependent resolution history'
            return
        for key in ('render_width', 'render_height'):
            require(a[key] == b[key], name + ' mismatched ' + key)
        row['reference_denoiser'] = b['denoiser']
        row['d3d12_hdr'] = difference(image, pixels(src / (name + '.pfm')))
        row['d3d12_display'] = difference(pixels(args.output / (name + '.png')), pixels(src / (name + '.png')))

    reference, _ = capture(args, 'pt64', 'frontier_mode=PathTracing', 'pt_samples=64', 'pt_bounces=4')

    if args.reference:
        report['pt64'] = {}
        compare('pt64', reference, report['pt64'])

    def run(name, frames=16, **opts):
        config = dict(frontier_mode='HybridRT', tvb2=1, rt_frames=frames,
                      rt_samples=2, rt_bounces=3, rt_motion=1)
        config.update(opts)
        image, log = capture(args, name, *(f'{k}={v}' for k, v in config.items()))
        stats = json.loads((args.output / f'{name}.pfm.json').read_text())
        require(stats['tvb2_active'] == bool(config['tvb2']) and stats['rt_frames'] == frames, name)
        require(stats['vb_materials'] == bool(opts.get('vb_materials')), name + ' material path')
        paths = [dict(re.findall(r'(\w+)=(\d+)', line)) for line in log.splitlines()
                 if line.startswith('[FrontierPaths]')]
        require(paths, name + ' missing path counters')
        counts = {k: sum(int(x[k]) for x in paths) for k in paths[0]}
        sizes = re.findall(r'render=(\d+x\d+) output=(\d+x\d+)', log)
        row = report[name] = dict(config=config, denoiser=stats['denoiser'], backend=stats['backend'],
                                  paths=counts, sizes=sorted(set(sizes)))
        row['scene'] = {key:stats[key] for key in ('vg_clusters', 'vg_shared_edges', 'lod_bytes',
                        'proxy_meshes', 'resident_base_triangles', 'texture_bytes', 'reduced_textures','vt_resident','vt_virtual')}
        compare(name, image, row)
        if frames >= 16:
            row.update(measure(log))
            times = [float(x) for x in re.findall(r'\[FrontierGraph\] gpu_ms=([\d.]+)',log)][5:]
            require(times and min(times)>0, name + ' missing GPU graph timings')
            row['graph_ms_median'] = float(np.median(times))
            row['graph_ms_p95'] = float(np.percentile(times,95))
            if config.get('rt_frame_ms'):
                row['last_8_graph_ms'] = times[-8:]
                row['last_8_median_ms'] = float(np.median(times[-8:]))
        if config.get('rt_view', 'Beauty') == 'Beauty':
            require(image.shape == reference.shape, name + ' wrong display extent')
            row['vs_pt'] = difference(reference, image)
            row['mean'] = float(image.mean())
            print(name, row.get('lighting_ms_median'), row['vs_pt']['mae'], flush=True)
        if config.get('rt_reuse') in ('GI', 'PT'):
            require(counts['diffuse'] > 0 and counts['visible'] > 0, name + ' no reconnections')
            require((counts['specular'] > 0) == (config['rt_reuse'] == 'PT'), name + ' specular reuse')
        if config.get('rt_adaptive') and config.get('rt_compact', 1):
            require(counts['shadow_jobs'] > 0, name + ' empty shadow queue')
        if config.get('rt_upscale'):
            require(len(set(re.findall(r'jitter=([^ ]+)', log))) > 4, name + ' fixed jitter')
            require(sizes and all(b == '960x540' for a,b in sizes) and any(a != b for a,b in sizes),
                    name + ' reconstruction dimensions')
        return image

    base = run('fixed')
    binned = run('materials', vb_materials=1)
    report['materials']['vs_fixed'] = difference(base, binned)
    n = run('normal', 3, rt_view='Normal')
    nb = run('normal_bins', 3, rt_view='Normal', vb_materials=1)
    report['normal_bins']['vs_fragment'] = err = difference(n, nb)
    require(err['mae'] < .002, 'inspect packed normals')
    tree = run('light_tree', rt_light_tree=1)
    require(not np.array_equal(base, tree), 'light proposals unchanged')
    run('gi', rt_light_tree=1, rt_reuse='GI')
    run('path', rt_light_tree=1, rt_reuse='PT')
    all_on = dict(rt_cache=1, rt_light_tree=1, rt_reuse='PT', rt_adaptive=1, vb_materials=1)
    run('combined', **all_on)
    require(report['combined']['cache_reuse'] > 0, 'no cache hits')
    run('reconstructed', **all_on, scale=.666667, rt_upscale=1)
    run('dynamic', 36, **all_on, rt_resolution_ms=2, rt_upscale=1)
    require(len(report['dynamic']['sizes']) > 1, 'no resolution changes')
    # Compare full wavefront traversal with the inline estimator, cache off.
    opts = dict(rt_adaptive=1, rt_view='Noisy', rt_reuse='PT', rt_guiding=1, vb_materials=1)
    scalar = run('inline', 8, **opts)
    split = run('split', 8, **opts, rt_wavefront=1)
    require(np.array_equal(scalar, split), 'split traversal changed raw lighting')
    counted = report['split']['paths']
    for k in ('traversal', 'guided_draws', 'deep_selected'):
        require(counted[k] > 0, 'inactive ' + k)
    run('guided', **all_on, rt_guiding=1, rt_wavefront=1)
    require(report['guided']['paths']['cache_stable'] > 0, 'no stable cells')
    run('guided_scaled', **all_on, rt_guiding=1, rt_wavefront=1, scale=.666667, rt_upscale=1)
    lod = run('gpu_lod', 3, rt_view='Normal', vg_lod_px=4)
    proxy = run('proxy', 3, rt_view='Normal', vg_rt_px=4)
    for key,frame in [('gpu_lod',lod), ('proxy',proxy)]:
        report[key]['vs_source'] = delta = difference(n,frame)
        require(delta['mae'] < .035, 'inspect LOD path ' + key)
    require(report['proxy']['vs_source']['mae']>0, 'proxy geometry did not change')
    # HybridRT limits LOD displacement against BLAS. In DiagnosticRaster the
    # screen-space error alone controls the GPU selection.
    def diagnostic(name, limit):
        png = args.output / (name + '.png')
        with png.with_suffix('.log').open('w') as stream:
            subprocess.run([args.viewer,args.scene,'--scene-camera','pipeline=Frontier',
                            'frontier_mode=DiagnosticRaster','tvb2=1','debug_view=Normal',
                            f'vg_lod_px={limit}','--output',png],check=True,
                           stdout=stream,stderr=subprocess.STDOUT)
        return pixels(png)
    baseline = diagnostic('raster_source',0)
    high = diagnostic('raster_lod',4)
    report['gpu_lod']['raster_change'] = err = difference(baseline,high)
    require(0 < err['mae'] < .04,'GPU LOD selection inactive or geometry mismatch')
    require(report['gpu_lod']['scene']['lod_bytes'] > 0, 'missing derived indices')
    geometry = report['proxy']['scene']
    require(geometry['vg_shared_edges'] and geometry['proxy_meshes'] and
            geometry['resident_base_triangles'] < report['fixed']['scene']['resident_base_triangles'],
            'cluster cut did not simplify')
    run('managed', **all_on, rt_guiding=1, rt_wavefront=1, vg_lod_px=2, vg_rt_px=1,
        vt_mb=64, scale=.666667, rt_upscale=1)
    managed = report['managed']['scene']
    require(managed['texture_bytes'] <= 64 * 1024**2 and managed['reduced_textures'] > 0,
            'texture residency budget missed')
    paged = run('paged', **all_on, rt_guiding=1, rt_wavefront=1, vg_lod_px=2, vg_rt_px=1,
                vt_mb=64, vt_pages=1, scale=.666667, rt_upscale=1)
    atlas = report['paged']['scene']
    require(0 < atlas['vt_resident'] < atlas['vt_virtual'] and atlas['texture_bytes'] <= 64*1024**2,
            'expected partial VT residency')
    require(report['paged']['vs_pt']['mae'] < .03, 'inspect combined output')
    fine = run('pages_vb', 4, rt_view='Noisy', vt_mb=64, vt_pages=1)
    hw = run('pages_hw', 4, rt_view='Noisy', vt_mb=64, vt_pages=1, tvb2=0)
    report['pages_vb']['vs_hw'] = err = difference(fine,hw)
    require(err['mae'] < .01, 'hardware and VB2 texture pages diverged')
    for key,opts in [('pt_albedo',[]),('pt_paged',['vt_mb=64','vt_pages=1'])]:
        albedo, _ = capture(args,key,'frontier_mode=PathTracing','pt_samples=1','pt_aov=Albedo',*opts)
        report[key] = dict(mean=float(albedo.mean()))
        compare(key,albedo,report[key])
        if key=='pt_albedo':
            full=albedo
        else:
            report[key]['vs_full'] = err = difference(full,albedo)
            require(0 < err['mae'] < .04, 'inspect page table lookup in reference path')
    run('frame_budget', 80, **all_on, rt_guiding=1, rt_wavefront=1, rt_frame_ms=16.67,
        rt_budget_ms=10, rt_upscale=1)
    # Resolve glTF addresses without changing the source scene or copying textures.
    scene = args.scene
    model = json.loads(scene.read_text())
    for item in model['materials']:
        item.setdefault('extensions', {})['KHR_materials_transmission'] = {'transmissionFactor': .55}
    extensions = model.setdefault('extensionsUsed', [])
    if 'KHR_materials_transmission' not in extensions:
        extensions.append('KHR_materials_transmission')
    with tempfile.NamedTemporaryFile(mode='w', dir=scene.parent, suffix='.gltf', delete=False) as asset:
        json.dump(model, asset)
    args.scene = Path(asset.name)
    try:
        opts = dict(rt_view='Noisy', rt_adaptive=1, vb_materials=1)
        plain = run('transmission_direct', 8, **opts, rt_compact=0)
        queued = run('transmission_queue', 8, **opts)
        require(report['transmission_queue']['paths']['transmission_jobs'] > 0, 'no transmission jobs')
        require(np.array_equal(plain, queued), 'queue ordering changed raw transmission')
        wave = run('transmission_wave', 8, **opts, rt_wavefront=1)
        require(np.array_equal(plain, wave), 'split traversal changed transmission')
        glass, _ = capture(args, 'transmission_pt', 'frontier_mode=PathTracing',
                           'pt_samples=8', 'pt_bounces=4')
        require(glass.shape == reference.shape, 'invalid glass PT')
        report['transmission_pt'] = dict(mean=float(glass.mean()))
        compare('transmission_pt', glass, report['transmission_pt'])
    finally:
        args.scene.unlink(missing_ok=True)
    (args.output / 'report.json').write_text(json.dumps(report, indent=2) + '\n')


if __name__ == '__main__':
    main()
