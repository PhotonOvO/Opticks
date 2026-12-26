"""Move an object above a static mirror and isolate the reflected footprint."""
import sys
from pathlib import Path

import bpy
import numpy as np

sys.path.insert(0, str(Path(__file__).parent))
from frontier_motion_test import draw, live


def run():
    dll = live.load_library(sys.argv[sys.argv.index('--') + 1])
    live.register()
    try:
        scene = bpy.context.scene
        cube = bpy.data.objects['Cube']
        cube.location.z = 1.35
        cube.scale = (.65, .65, .65)
        cube.shape_key_add(name='Basis')
        morph = cube.shape_key_add(name='Slide')
        morph.value = 0
        for v in morph.data:
            v.co.x -= .3
        bpy.ops.mesh.primitive_plane_add(size=20)
        mirror = bpy.context.object
        mat = bpy.data.materials.new('Mirror')
        mat.roughness = .05
        mat.metallic = 1
        if mat.node_tree:
            node = mat.node_tree.nodes.get("Principled BSDF")
            node.inputs["Roughness"].default_value = .05
            node.inputs["Metallic"].default_value = 1
        mirror.data.materials.append(mat)
        settings = scene.mgip_render
        settings.pipeline = 'Frontier'
        settings.frontier_mode = 'HybridRT'
        settings.tvb2 = settings.rt_motion = settings.rt_adaptive = True
        settings.rt_samples = 2
        settings.rt_bounces = 2
        session = live.Session(dll, 640, 360)
        live._sessions[0] = session
        footprints = []
        for shape in (False, True):
            images = []
            for mode in ('Motion', 'ReflectionMotion'):
                cube.location.x = 0
                morph.value = 0
                settings.rt_view = mode
                draw(session)
                if shape:
                    morph.value = 1
                else:
                    cube.location.x = -.195
                images.append(draw(session)[:, :, :3].max(axis=2))
            # Exclude the moving cube itself and count only the moving image on the floor.
            footprints.append((images[0] < 2) & (images[1] > 5))
            count = np.count_nonzero(footprints[-1])
            print("Reflected pixels", shape, count, [(i.max(),i.mean()) for i in images], flush=True)
            assert count > 100
        # Both updates translate by the same world-space offset. GGX jitter
        # changes the silhouette slightly between submissions.
        rigid, morph = footprints
        overlap = np.count_nonzero(rigid & morph) / np.count_nonzero(rigid | morph)
        assert overlap > .85, overlap
        print('Frontier reflection passed', session.stats['denoiser'], overlap)
    finally:
        live.unregister()


if __name__ == '__main__':
    run()
