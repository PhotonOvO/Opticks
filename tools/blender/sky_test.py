"""Factory-startup Blender regression for the packaged Lilienstein environment."""
import sys
import time
from pathlib import Path

import bpy
import numpy as np
from mathutils import Vector

sys.path.insert(0, str(Path(__file__).parent))
import mgip_live as live


def main():
    dll = live.load_library(sys.argv[-1])
    live.register()
    ctx = bpy.context
    settings = ctx.scene.mgip_render
    settings.pipeline = 'Frontier'
    settings.pt_samples = 4
    settings.pt_sky = 0.4
    session = live.Session(dll, 384, 216)
    live._sessions[0] = session
    cam = ctx.scene.camera
    cam.location = (0, 0, 20)

    def draw(direction):
        cam.rotation_euler = Vector(direction).to_track_quat('-Z', 'Y').to_euler()
        ctx.view_layer.update()
        graph = ctx.evaluated_depsgraph_get()
        view = live.camera(cam.matrix_world.inverted(),
                           cam.calc_matrix_camera(graph, x=session.width, y=session.height), 1)
        deadline = time.monotonic() + 90
        while True:
            session.sync(graph, view)
            session.poll()
            if not session.busy():
                return session.pixels[:, :, :3].astype(float)
            if time.monotonic() > deadline:
                raise TimeoutError('Sky render timeout')
            time.sleep(0.005)

    try:
        for mode in ('HybridRT', 'PathTracing'):
            settings.frontier_mode = mode
            settings.pt_sky_yaw = 0
            up = draw((0, 0, 1)).mean(axis=(0, 1))
            # Exclude the default cube directly below the camera.
            down = draw((0, 0, -1))[:60].mean(axis=(0, 1))
            assert up[2] > up[0] and down[1] > down[2], (mode, up, down)
            front = draw((0, 1, 0))
            settings.pt_sky_yaw = 90
            rotated = draw((1, 0, 0))
            error = np.abs(front - rotated).mean()
            assert error < 1, (mode, error)
            print('Sky orientation passed', mode, error, flush=True)
    finally:
        session.close()
        live.unregister()


if __name__ == '__main__':
    main()
