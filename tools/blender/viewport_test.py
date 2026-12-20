"""Launch in a disposable factory-startup Blender UI process."""
import sys
import time
import traceback
from pathlib import Path

import bpy

sys.path.insert(0, str(Path(__file__).parent))
import mgip_live as live

large = sys.argv[-1].endswith('.gltf')
live.load_library(sys.argv[-2] if large else sys.argv[-1])
live.register()
if large:
    bpy.data.objects.remove(bpy.data.objects['Cube'], do_unlink=True)
    bpy.ops.import_scene.gltf(filepath=sys.argv[-1])
    from mathutils import Vector
    points = [o.matrix_world @ Vector(p) for o in bpy.context.scene.objects if o.type == 'MESH' for p in o.bound_box]
    low, high = [Vector([fn(axis) for axis in zip(*points)]) for fn in (min, max)]
    view = next(a for a in bpy.context.screen.areas if a.type == 'VIEW_3D').spaces.active
    view.clip_end = max(1000, (high - low).length * 10)
    view.clip_start = 0.1
    view.region_3d.view_location = (low + high) / 2
    view.region_3d.view_distance = (high - low).length
    view.region_3d.view_rotation = Vector((-0.45, 0.55, -0.35)).to_track_quat('-Z', 'Y')
    bpy.ops.object.select_all(action='DESELECT')
target = max((o for o in bpy.context.scene.objects if o.type == 'MESH'),
             key=lambda o: o.dimensions.length).name
x = bpy.data.objects[target].location.x
scene = bpy.context.scene
scene.render.engine = 'MGIP_NATIVE'
bpy.data.objects['Light'].data.type = 'SUN'
bpy.data.objects['Light'].data.energy = 4
area = next(a for a in bpy.context.screen.areas if a.type == 'VIEW_3D')
area.spaces.active.shading.type = 'RENDERED'
start = time.monotonic()
phase = 0


def log_sync(self, graph, view):
    t = time.monotonic()
    base_sync(self, graph, view)
    if phase == 2:
        print('MGIP undo sync', round((t - undo_start) * 1000, 2),
              round((time.monotonic() - t) * 1000, 2), self.rev, self.shown, len(self.changed), flush=True)


base_sync = live.Session.sync
live.Session.sync = log_sync


def step():
    global phase, undo_start
    try:
        if time.monotonic() - start > 70:
            raise TimeoutError('No viewport response')
        session = next(iter(live._sessions.values()), None)
        if session and session.error:
            raise ValueError(session.error)
        if not session or not session.texture or session.busy():
            return 0.1
        if phase == 0:
            from native_test import capture
            capture(Path(sys.argv[-2] if large else sys.argv[-1]).parent / 'viewport.png', session.pixels)
            print('MGIP draw', session.width, session.height, session.primitives, len(session.packed), session.pixels[:, :, :3].max(), flush=True)
            assert session.pixels[:, :, :3].max() > 20
            if not large:
                bpy.context.scene.mgip_render.debug_view = 'Normal'
            bpy.ops.ed.undo_push(message='Before transform')
            bpy.data.objects[target].location.x = x + 1
            bpy.ops.ed.undo_push(message='After transform')
            phase = 1
            return 0.3
        if phase == 1:
            assert abs(bpy.data.objects[target].location.x - x - 1) < 0.001 and session.patches > 0
            undo_start = time.monotonic()
            with bpy.context.temp_override(area=area):
                bpy.ops.ed.undo()
            print('MGIP UI undo_ms', 1000 * (time.monotonic() - undo_start), flush=True)
            phase = 2
            return 0.01
        assert abs(bpy.data.objects[target].location.x - x) < 0.001 and session.builds == 1 and session.patches > 1
        print('MGIP UI recovery_ms', 1000 * (time.monotonic() - undo_start), session.inspected, flush=True)
        print('MGIP VIEWPORT PASS', session.texture_rev, session.builds, flush=True)
    except Exception:
        traceback.print_exc()
    area.spaces.active.shading.type = 'SOLID'
    live.unregister()
    bpy.ops.wm.quit_blender()


bpy.app.timers.register(step, first_interval=0.2)
