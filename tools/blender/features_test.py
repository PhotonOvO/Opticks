"""Run under factory-startup Blender with the DLL and optional pipeline names after --."""
import json
import os
import sys
import time
from pathlib import Path

import bpy

sys.path.insert(0, str(Path(__file__).parent))
import mgip_live as live

args = sys.argv[sys.argv.index('--') + 1:]
dll = live.load_library(args[0])
live.register()
ctx = bpy.context
settings = ctx.scene.mgip_render
sun = bpy.data.objects['Light']
sun.data.type = 'SUN'
sun.data.energy = 3
ctx.view_layer.update()
s = live.Session(dll, 640, 360)
live._sessions[0] = s


def draw():
    graph = ctx.evaluated_depsgraph_get()
    cam = ctx.scene.camera.evaluated_get(graph)
    view = live.camera(cam.matrix_world.normalized().inverted(),
                       cam.calc_matrix_camera(graph, x=s.width, y=s.height), 1)
    deadline = time.monotonic() + 120
    while True:
        s.sync(graph, view)
        s.poll()
        if not s.busy():
            break
        if time.monotonic() > deadline:
            raise TimeoutError('Render timeout')
        time.sleep(0.005)
    assert s.stats['pipeline'] == settings.pipeline and s.builds == 1
    print('FEATURE TEST', json.dumps(s.stats), flush=True)


try:
    assert all(hasattr(settings, p['key']) for p in live._catalog)
    draw()
    settings.bloom = settings.gtao = settings.ssr = settings.taa = True
    draw()
    settings.bloom = settings.gtao = settings.ssr = settings.taa = False
    settings.scale = 0.75
    draw()
    settings.scale = 1
    for name in args[1:]:
        settings.pipeline = name
        draw()
        if name == 'HMobile':
            assert not settings.taa and not settings.bloom  # explicit edits survive a switch
            assert not s.stats['preview_sun_active']
            if s.stats['probe_gi']:
                assert s.stats['mode'] == 'RT DDGI' and s.stats['probe_dispatch']
                assert s.stats['probe_cascades'] == 3
                assert settings.probe_multi_bounce and s.stats['probe_multi_bounce_active']
                settings.probe_multi_bounce = False
                draw()
                assert s.stats['probe_dispatch'] and not s.stats['probe_multi_bounce_active']
                settings.probe_multi_bounce = True
                draw()
                assert s.stats['probe_multi_bounce_active']
                settings.debug_view = 'Probes'
                for layer in ('Both', 'Outer', 'All'):
                    settings.probe_cascade = layer
                    draw()
                settings.probe_cascade = 'Near'
                for view_name in ('DDGI Irradiance', 'DDGI Visibility', 'DDGI Cascades'):
                    settings.debug_view = view_name
                    draw()
                    assert s.stats['probe_dispatch']
                settings.debug_view = 'Shaded'
            settings.probe_gi = False
            draw()
            assert s.stats['mode'] == 'Raster'
            settings.rtgi = settings.rtao = settings.direct = True
            draw()
            if s.stats['rtgi']:
                assert s.stats['mode'] == 'HybridRT' and not s.stats['probe_dispatch']
            settings.rtgi = settings.rtao = settings.direct = False
            settings.probe_gi = True
            draw()
            if s.stats['probe_gi']:
                assert s.stats['mode'] == 'RT DDGI' and s.stats['probe_dispatch']
        if name == 'Frontier' and s.stats.get('ray_query'):
            uploads = s.stats['scene_uploads']
            switches = s.stats['mode_switches']
            settings.frontier_mode = 'PathTracing'
            settings.pt_samples = 3
            draw()
            assert s.stats['mode'] == 'PathTracing' and s.stats['spp'] == 3
            settings.pt_aov = 'Normal'
            draw()
            assert s.stats['aov'] == 2 and s.stats['spp'] == 3
            settings.pt_aov = 'Beauty'
            settings.pt_samples = 5
            draw()
            assert s.stats['aov'] == 0 and s.stats['spp'] == 5
            if s.stats.get('hybrid_compiled'):
                settings.frontier_mode = 'HybridRT'
                settings.tvb2 = True
                draw()
                assert s.stats['tvb2_active'] and not s.stats['compute_atlas'], s.stats
                metalfx = (s.stats['backend'] == 'metal' and
                           os.environ.get('MGIP_FRONTIER_DENOISER', 'auto') in ('metalfx', 'auto'))
                expected = 'MTL4FXTemporalDenoisedScaler' if metalfx else 'REBLUR_DIFFUSE_SPECULAR'
                assert s.stats['denoiser'] == expected, s.stats
                ctx.scene.camera.location.x += 0.15
                ctx.view_layer.update()
                draw()
                ctx.scene.camera.location.x -= 0.15
                ctx.view_layer.update()
                # Fixed camera. A translation to the left gives positive previous-minus-current U.
                cube = bpy.data.objects['Cube']
                settings.rt_motion = settings.rt_cache = settings.rt_adaptive = True
                settings.rt_samples = settings.rt_bounces = 2
                settings.rt_view = 'Motion'
                for vb in (True, False):
                    settings.tvb2 = vb
                    draw()
                    cube.location.x -= 0.15
                    ctx.view_layer.update()
                    draw()
                    assert s.stats['rt_motion'] and s.stats['rt_cache'] and s.stats['rt_adaptive']
                    assert s.stats['tvb2_active'] == vb and s.pixels[:, :, :3].max() > 5
                    # Changing compaction forces another submission without moving the object.
                    settings.rt_compact = not settings.rt_compact
                    draw()
                    assert s.pixels[:, :, :3].max() <= 2
                cube.location.x += 0.30
                ctx.view_layer.update()
                settings.rt_motion = settings.rt_cache = settings.rt_adaptive = False
                settings.rt_samples = settings.rt_bounces = 1
                settings.rt_view = 'Beauty'
                settings.tvb2 = True
                settings.rt_compact = False
                draw()
                assert s.stats['mode'] == 'HybridRT'
                settings.rt_upscale = settings.vb_materials = settings.rt_light_tree = True
                settings.rt_samples = settings.rt_bounces = 2
                for scale, reuse in ((.75, 'GI'), (.75, 'PT'), (.75, 'Off'), (1., 'Off')):
                    settings.rt_reuse = reuse
                    settings.rt_cache = settings.rt_adaptive = reuse != 'Off'
                    settings.scale = scale
                    draw()
                    assert s.stats['mode'] == 'HybridRT'
                    assert s.stats['scene_uploads'] == uploads
                    assert s.stats['vb_materials'] and s.stats['rt_upscale']
                    assert s.stats['render_width'] == int(scale * 640)
                    assert s.stats['rt_reuse'] == ('Off', 'GI', 'PT').index(reuse)
                settings.rt_guiding = settings.rt_wavefront = True
                draw()
                assert s.stats['rt_guiding'] and s.stats['rt_wavefront']
                assert s.stats['scene_uploads'] == uploads
                if os.environ.get("MGIP_TEST_FRONTIER_PROGRAMS") == "1":
                    import numpy as np
                    settings.rt_view = 'Normal'
                    control = None
                    for queued, reuse in ((1, 'PT'), (0, 'PT'), (0, 'Off'), (1, 'GI'), (1, 'Off')):
                        settings.rt_wavefront = bool(queued)
                        settings.rt_reuse = reuse
                        draw()
                        assert s.stats['scene_uploads'] == uploads
                        assert s.stats['rt_wavefront'] == bool(queued)
                        assert s.stats['rt_reuse'] == ('Off', 'GI', 'PT').index(reuse)
                        if control is None:
                            control = s.pixels[:, :, :3].copy()
                            assert np.ptp(control) > 0
                        else:
                            assert np.array_equal(control, s.pixels[:, :, :3])
                    print('Frontier program switches passed', flush=True)
                settings.rt_guiding = settings.rt_wavefront = False
                settings.rt_upscale = settings.vb_materials = settings.rt_light_tree = False
                settings.tvb2 = False
                settings.frontier_mode = 'PathTracing'
                draw()
                assert s.stats['mode'] == 'PathTracing' and s.stats['spp'] == 5
            settings.frontier_mode = 'DiagnosticRaster'
            settings.pt_samples = 4
            settings.tvb2 = settings.atlas = True
            draw()
            assert s.stats['tvb2_active'] and s.stats['compute_atlas'], s.stats
            settings.tvb2 = settings.atlas = False
            draw()
            assert not s.stats['tvb2_active'] and not s.stats['compute_atlas'], s.stats
            assert s.stats['scene_uploads'] == uploads
            assert s.stats['mode_switches'] == switches + (4 if s.stats['hybrid_compiled'] else 2)
            for value in (2., 0.):
                settings.vg_lod_px = settings.vg_rt_px = value
                settings.vt_mb = value * 32
                draw()
                assert s.stats['vg_lod_px'] == value and s.stats['vg_rt_px'] == value
                assert s.stats['vt_mb'] == value * 32
    print('MGIP features passed', flush=True)
finally:
    live.unregister()
