"""Run with Blender --factory-startup -b -P this_file -- path/to/MGIPNative.dylib."""
import sys
import time
from pathlib import Path

import bpy
import numpy as np

sys.path.insert(0, str(Path(__file__).parent))
import mgip_live as live


def draw(session):
    ctx = bpy.context
    ctx.view_layer.update()
    graph = ctx.evaluated_depsgraph_get()
    cam = ctx.scene.camera.evaluated_get(graph)
    view = live.camera(cam.matrix_world.normalized().inverted(),
                       cam.calc_matrix_camera(graph, x=session.width, y=session.height), 1)
    begin = time.monotonic()
    deadline = begin + 90
    while True:
        session.sync(graph, view)
        session.poll()
        if not session.busy():
            break
        if time.monotonic() > deadline:
            raise TimeoutError('HybridRT frame timed out')
        time.sleep(.002)
    print(f"[FrontierFrameWait] ms={(time.monotonic()-begin)*1000:.3f}", flush=True)
    assert session.builds == 1 and session.stats["tvb2_active"] == ctx.scene.mgip_render.tvb2
    return session.pixels[:, :, :3].copy()


def run():
    dll = live.load_library(sys.argv[sys.argv.index('--') + 1])
    live.register()
    try:
        scene = bpy.context.scene
        sun = bpy.data.objects['Light']
        sun.data.type = 'SUN'
        sun.data.energy = 3
        mat = bpy.data.objects['Cube'].active_material
        mat.roughness = .05
        if mat.node_tree:
            mat.node_tree.nodes.get('Principled BSDF').inputs['Roughness'].default_value = .05
        settings = scene.mgip_render
        settings.pipeline = 'Frontier'
        settings.frontier_mode = 'HybridRT'
        settings.tvb2 = settings.rt_motion = settings.rt_adaptive = True
        settings.rt_samples = 3
        settings.rt_bounces = 3
        # Exercise partial threadgroups at both viewport edges.
        session = live.Session(dll, 643, 363)
        live._sessions[0] = session
        start = scene.camera.location.x
        means = []
        for mode in ('Motion', 'ReflectionMotion'):
            settings.rt_view = mode
            scene.camera.location.x = start
            draw(session)
            readings = []
            for frame in range(1, 7):
                scene.camera.location.x = start + .12 * frame
                readings.append(draw(session).mean())
            means.append(float(np.mean(readings)))
        # The virtual image of the distant sky has far less parallax than the cube.
        assert means[0] > .1 and means[1] < means[0] * .5, means
        scene.camera.location.x = start
        settings.rt_view = 'Noisy'
        raw = []
        for compact in (False, True):
            settings.rt_compact = compact
            raw.append(draw(session))
        # Frame-dependent RNG changes shading. Check the silhouette instead.
        settings.rt_view = 'Normal'
        a = draw(session)
        settings.rt_compact = False
        b = draw(session)
        assert np.array_equal(a, b) and a.max() > 10 and all(x.max() > 0 for x in raw)
        settings.rt_view = 'Beauty'
        settings.rt_cache = settings.rt_compact = True
        for frame in range(60):
            scene.camera.location.x = start + .3 * np.sin(frame * .15)
            assert draw(session).max() > 10
        print('Frontier motion passed', means, session.stats['denoiser'])
    finally:
        live.unregister()


if __name__ == "__main__":
    run()
