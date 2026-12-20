import statistics
import struct
import zlib
import time
from pathlib import Path

import bpy
import numpy as np

import mgip_live as live


def capture(path, pixels):
    def chunk(tag, payload):
        return (struct.pack(">I", len(payload)) + tag + payload
                + struct.pack(">I", zlib.crc32(tag + payload)))
    h, w, channels = pixels.shape
    assert channels == 4
    rows = b"".join(b"\0" + row[:, :3].tobytes() for row in pixels)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" +
                     chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def run(dll, name, samples):
    ctx = bpy.context
    live.load_library(dll)
    live.register()
    s = live.Session(live.load_library(dll), 960, 540)
    live._sessions[0] = s
    clock = time.perf_counter

    def frame():
        start = clock()
        ctx.view_layer.update()
        graph = ctx.evaluated_depsgraph_get()
        cam = ctx.scene.camera.evaluated_get(graph)
        view = live.camera(cam.matrix_world.normalized().inverted(),
                           cam.calc_matrix_camera(graph, x=s.width, y=s.height), 1)
        maximum = 0
        while True:
            tick = clock()
            s.sync(graph, view)
            s.poll()
            maximum = max(maximum, clock() - tick)
            if s.error:
                raise RuntimeError(s.error)
            if not s.busy():
                return (clock() - start) * 1000, maximum * 1000
            if clock() - start > 180:
                raise TimeoutError("Native viewport timed out")
            time.sleep(0.001)

    try:
        print('MGIP first', frame(), s.primitives, flush=True)
        assert s.shown and np.max(s.pixels[:, :, :3]) > 20
        output = Path(dll).parent / ('native_bistro.png' if samples > 5 else 'native_cube.png')
        capture(output, s.pixels)
        for key in ('camera', 'object'):
            data = []
            for _ in range(samples):
                obj = ctx.scene.camera if key == 'camera' else bpy.data.objects[name]
                obj.location.x += 0.05
                previous = s.rev
                data.append(frame())
                assert s.rev > previous and s.builds == 1
            for label, values in zip(('response', 'tick'), zip(*data)):
                print('MGIP', key, label, 'median/p95/max', statistics.median(values),
                      sorted(values)[int(0.95 * len(values))], max(values), flush=True)

        if samples < 5:
            settings = ctx.scene.mgip_render
            original_frame = s.pixels.copy()
            settings.debug_view = 'Normal'
            frame()
            assert not np.array_equal(original_frame, s.pixels), "Normal debug view unchanged"
            settings.debug_view = 'Shaded'
            settings.exposure = 0.2
            frame()
            assert not np.array_equal(original_frame, s.pixels), "Exposure unchanged"
            settings.exposure = 1
            frame()
            assert s.stats['pipeline'] == 'Mobile' and s.builds == 1
            print('MGIP metadata and debug passed', len(live._catalog), flush=True)
            mat = bpy.data.objects[name].active_material
            before = s.pixels.copy()
            mat.node_tree.nodes.get('Principled BSDF').inputs['Base Color'].default_value = (0.8, 0.1, 0.05, 1)
            print('MGIP material', frame(), flush=True)
            assert not np.array_equal(s.pixels, before)
            bpy.data.objects['Light'].data.energy = 1
            print('MGIP light', frame(), flush=True)
        bpy.ops.ed.undo_push(message='MGIP base')
        original = bpy.data.objects[name].location.x
        bpy.data.objects[name].location.x += 1
        frame()
        bpy.ops.ed.undo_push(message='MGIP moved')
        prior = s.rev
        start = clock()
        result = bpy.ops.ed.undo()
        undo_ms = (clock() - start) * 1000
        print('MGIP undo flags', len(s.geometry_dirty), len(s.changed), s.inspected, flush=True)
        recovered = frame()
        print('MGIP undo', result, undo_ms, 'sync', recovered, 'builds', s.builds,
              'patches', s.patches, 'meshes checked', s.inspected, flush=True)
        assert abs(bpy.data.objects[name].location.x - original) < 1.e-4
        assert s.rev > prior and s.builds == 1
        if samples < 5:
            assert bpy.ops.ed.redo() == {'FINISHED'}
            frame()
            assert s.builds == 1 and abs(bpy.data.objects[name].location.x - original - 1) < 1.e-4
            bpy.ops.ed.undo_push(message='Geometry base')
            before = s.hashes[name]
            obj = bpy.data.objects[name]
            obj.data.vertices[0].co.z += 1
            obj.data.update()
            print("MGIP geometry", frame(), s.builds, flush=True)
            assert s.builds == 2
            bpy.ops.ed.undo_push(message='Geometry edit')
            assert bpy.ops.ed.undo() == {'FINISHED'}
            frame()
            assert s.builds == 3 and s.hashes[name] == before
            print('MGIP geometry undo passed', flush=True)
        print("MGIP native passed", flush=True)
    finally:
        live.unregister()
