"""Exercise evaluated armature and shape-key motion with the factory cube."""
import sys
from pathlib import Path

import bpy

sys.path.insert(0, str(Path(__file__).parent))
from frontier_motion_test import draw, live


def run():
    dll = live.load_library(sys.argv[sys.argv.index('--') + 1])
    live.register()
    try:
        scene = bpy.context.scene
        cube = bpy.data.objects['Cube']
        cube.shape_key_add(name='Basis')
        morph = cube.shape_key_add(name='Slide')
        morph.value = 0
        for v in morph.data:
            v.co.x -= .5
        bpy.ops.object.armature_add()
        rig = bpy.context.object
        bone = rig.pose.bones[0]
        modifier = cube.modifiers.new('Rig', 'ARMATURE')
        modifier.object = rig
        group = cube.vertex_groups.new(name=bone.name)
        group.add(list(range(len(cube.data.vertices))), 1., 'REPLACE')
        settings = scene.mgip_render
        settings.pipeline = 'Frontier'
        settings.frontier_mode = 'HybridRT'
        settings.rt_motion = settings.rt_cache = settings.rt_adaptive = True
        settings.rt_samples = settings.rt_bounces = 2
        settings.rt_view = 'Motion'
        session = live.Session(dll, 640, 360)
        live._sessions[0] = session
        for vb in (True, False):
            settings.tvb2 = vb
            draw(session)
            for kind in ('bone', 'shape'):
                if kind == 'bone':
                    bone.location.x -= .2
                else:
                    morph.value += .4
                moving = draw(session)
                print('Deform', vb, kind, moving.max(), flush=True)
                assert session.stats['deformed_nodes'] == 1 and session.stats['scene_uploads'] == 1
                assert moving.max() > 5
                settings.rt_compact = not settings.rt_compact
                assert draw(session).max() <= 2
        print('Frontier deformation passed')
    finally:
        live.unregister()


if __name__ == '__main__':
    run()
