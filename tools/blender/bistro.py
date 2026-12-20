"""Blender background benchmark. Pass MGIPNative.dll and bistro.gltf after --."""
import sys
import time
import statistics
from pathlib import Path

import bpy
from mathutils import Vector

sys.path.insert(0, str(Path(__file__).parent))
import mgip_live as live

clock = time.perf_counter
exe, source = sys.argv[-2:]
bpy.ops.wm.read_factory_settings(use_empty=True)
start = clock()
bpy.ops.import_scene.gltf(filepath=source)
ctx = bpy.context
meshes = [o for o in ctx.scene.objects if o.type == 'MESH']
print('BISTRO import', clock() - start, len(meshes), flush=True)
points = [o.matrix_world @ Vector(p) for o in meshes for p in o.bound_box]
low, high = [Vector([func(axis) for axis in zip(*points)]) for func in (min, max)]
center = (high + low) / 2
extent = (high - low).length
bpy.ops.object.camera_add(location=center + Vector((0.45, -0.55, 0.35)) * extent)
cam = ctx.object
cam.rotation_euler = (center - cam.location).to_track_quat('-Z', 'Y').to_euler()
cam.data.clip_end = extent * 5
cam.data.lens = 32
ctx.scene.camera = cam
bpy.ops.object.light_add(type='SUN')
ctx.object.data.energy = 3
ctx.object.rotation_euler = (0.4, -0.3, 0)
ctx.view_layer.update()
import native_test
native_test.run(exe, max(meshes, key=lambda o: o.dimensions.length).name, 30)
