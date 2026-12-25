"""Run in a fresh Blender UI with -- addon.zip scene.gltf output_dir."""
import sys
import time
import traceback
import zipfile
from pathlib import Path

import bpy
import numpy as np

if '--factory-startup' not in sys.argv or bpy.data.filepath:
    raise RuntimeError('Use a disposable Blender process with --factory-startup')
# Optionally pass --roughness MATERIAL before the three paths.
roughness = None
archive, scene_path, out = map(Path, sys.argv[-3:])
out.mkdir(parents=True, exist_ok=True)
with zipfile.ZipFile(archive) as package:
    package.extractall(out / 'addon')
sys.path.insert(0, str(out / 'addon'))
import mgip_live as live

bpy.context.preferences.view.show_splash = False
live.register()
scene = bpy.context.scene
for obj in list(scene.objects):
    bpy.data.objects.remove(obj, do_unlink=True)
bpy.ops.import_scene.gltf(filepath=str(scene_path))
bpy.ops.object.select_all(action='DESELECT')
cam = next(o for o in scene.objects if o.type == 'CAMERA')
scene.camera = cam
cam.data.show_passepartout = False
scene.render.engine = 'MGIP_NATIVE'
assert not scene.mgip_render.taa and not scene.mgip_render.bloom
scene.mgip_render.pipeline = 'HMobile'
assert scene.mgip_render.taa and scene.mgip_render.bloom
probes = '--probes' in sys.argv
if probes:
    scene.mgip_render.debug_view = 'Probes'
    scene.mgip_render.probe_cascade = 'Near'
bounce = '--bounce' in sys.argv
shaded = '--shaded' in sys.argv or bounce
if shaded:
    # Exercise the packaged environment with no authored light contribution.
    assert '--roughness' in sys.argv and scene.mgip_render.pt_sky > 0
    for obj in list(scene.objects):
        if obj.type == 'LIGHT':
            bpy.data.objects.remove(obj, do_unlink=True)
else:
    scene.mgip_render.pt_sky = 1.5
if '--roughness' in sys.argv:
    mat = bpy.data.materials[sys.argv[sys.argv.index('--roughness') + 1]]
    roughness = live.surface_bsdf(mat).inputs['Roughness']
    assert not roughness.is_linked
    roughness.default_value = 0.05
    if bounce:
        # Only the floor emits light. Disable screen effects so changes on the
        # upper arches cannot be due to bloom or screen-space reflections.
        scene.mgip_render.pt_sky = 0
        scene.mgip_render.preview_sun = False
        scene.mgip_render.bloom = scene.mgip_render.ssr = scene.mgip_render.taa = False
        roughness.node.inputs['Metallic'].default_value = 0
        roughness.node.inputs['Emission Strength'].default_value = 1
        roughness.node.inputs['Emission Color'].default_value = (1, 0, 0, 1)
    elif shaded:
        roughness.node.inputs['Metallic'].default_value = 1.0
    scene.mgip_render.debug_view = 'Shaded' if shaded else 'Roughness'
    obj = next(o for o in scene.objects if o.type == 'MESH' and o.active_material == mat)
    bpy.context.view_layer.objects.active = obj
    obj.select_set(True)
    bpy.context.window.workspace = bpy.data.workspaces['Shading']


def setup():
    global area, view
    if roughness is not None and bpy.context.window.workspace.name != 'Shading':
        return 0.1
    area = next(a for a in bpy.context.screen.areas if a.type == 'VIEW_3D')
    view = area.spaces.active
    view.overlay.show_overlays = False
    view.region_3d.view_perspective = 'CAMERA'
    view.shading.type = 'RENDERED'
    next(a for a in bpy.context.screen.areas if a.type == 'PROPERTIES').spaces.active.context = 'RENDER'
    bpy.app.timers.register(step, first_interval=0.5)


start = time.monotonic()
previous = None
revision = 0
ready = 0


def step():
    global previous, revision, ready
    try:
        if time.monotonic() - start > 90:
            raise TimeoutError('No viewport update')
        s = next(iter(live._sessions.values()), None)
        if s and s.error:
            raise RuntimeError(s.error)
        if not s or not s.texture or s.busy() or s.texture_rev <= revision:
            return 0.2
        # Let Blender present the updated texture before reading the window.
        if ready != s.texture_rev:
            ready = s.texture_rev
            return 0.6
        print('MGIP viewport', s.texture_rev, s.stats, flush=True)
        assert s.stats['backend'] == 'metal' and s.stats['pipeline'] == 'HMobile'
        assert s.stats['mode'] == 'RT DDGI' and s.stats['probe_dispatch']
        assert s.stats['probe_cascades'] == 3 and s.stats['probe_rays'] == 64
        assert s.stats['preview_sun_active'] == (not bounce and not any(o.type == 'LIGHT' for o in scene.objects))
        if shaded:
            assert s.refinements > 0
        rgb = s.pixels[:, :, :3].astype(np.float32)
        assert rgb.std() > 10, 'Flat viewport'
        path = out / ('atrium.png' if previous is None else 'moved.png')
        if 'FINISHED' not in bpy.ops.screen.screenshot(filepath=str(path)):
            raise RuntimeError('Screenshot failed')
        if previous is None:
            previous = rgb
            revision = s.texture_rev
            if probes:
                scene.mgip_render.debug_view = 'Shaded'
            elif roughness is None:
                cam.location.z += 1.0
                area.tag_redraw()
            else:
                # Edit the actual Shader Editor tree. Writing mat.node_tree directly
                # would mask a stale editor still showing the startup material.
                editor = next(a.spaces.active for a in bpy.context.screen.areas
                              if a.type == 'NODE_EDITOR' and a.spaces.active.tree_type == 'ShaderNodeTree')
                print('MGIP editor', obj.name, editor.id, editor.edit_tree, flush=True)
                assert editor.id == mat and editor.edit_tree == mat.node_tree
                slider = editor.edit_tree.nodes[roughness.node.name].inputs['Roughness']
                if bounce:
                    slider.node.inputs['Emission Color'].default_value = (0, 1, 0, 1)
                else:
                    slider.default_value = 1.0
            return 0.6
        delta = np.abs(rgb - previous).mean()
        assert delta > 1, 'Edit did not change the frame'
        if bounce:
            assert s.patches > 0 and s.values[mat.name_full][0][6:] == (0, 1, 0)
            top = s.height // 3
            first = previous[:top].mean(axis=(0, 1))
            last = rgb[:top].mean(axis=(0, 1))
            print('DDGI upper wall RGB', first, last, flush=True)
            assert first[0] > last[0] + 2 and last[1] > first[1] + 2
        elif roughness is not None:
            assert s.patches > 0 and s.values[mat.name_full][0][5] == 1.0
        assert s.builds == 1 and s.stats['scene_uploads'] == 1
        # Changes in the status bar or node editor do not prove the frame was presented.
        region = next(r for r in area.regions if r.type == 'WINDOW')
        def viewport_pixels(filename):
            image = bpy.data.images.load(str(filename), check_existing=False)
            try:
                w, h = image.size
                pixels = np.empty(w * h * 4, dtype=np.float32)
                image.pixels.foreach_get(pixels)
                return pixels.reshape(h, w, 4)[region.y:region.y + region.height,
                                               region.x:region.x + region.width, :3].copy()
            finally:
                bpy.data.images.remove(image)
        difference = np.abs(viewport_pixels(out / 'atrium.png') - viewport_pixels(path))
        assert np.mean(difference.max(axis=2) > 0.01) > 0.01, 'Viewport did not update'
        print('MGIP VIEWPORT PASS', float(delta), 'builds', s.builds, flush=True)
    except Exception:
        traceback.print_exc()
        print('MGIP VIEWPORT FAIL', flush=True)
    view.shading.type = 'SOLID'
    live.unregister()
    bpy.ops.wm.quit_blender()


bpy.app.timers.register(setup, first_interval=0.5)
