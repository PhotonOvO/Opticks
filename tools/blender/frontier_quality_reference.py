"""Blender -b --factory-startup -P this_file -- VIEW.gltf NEW_DIRECTORY"""
import hashlib
import json
import math
from pathlib import Path
import sys

import bpy

args = sys.argv[sys.argv.index("--")+1:]
source, root = [Path(p).resolve() for p in args[:2]]
depth_study = args[2:] == ["--depth-study"]
components = args[2:] == ["--components"]
if not components and not depth_study and args[2:] not in ([], ["--fixture"], ["--fixture-convergence"]):
    raise ValueError("expected scene.gltf directory [--fixture | --fixture-convergence | --depth-study | --components]")
root.mkdir(parents=True, exist_ok=False)
doc = json.loads(source.read_text())
camera, = doc["cameras"]
spec = camera["perspective"]
if not math.isclose(spec.get("aspectRatio", 16/9) if components else spec["aspectRatio"], 16/9):
    raise ValueError("expected 16:9 camera")
bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.gltf(filepath=str(source))
scene = bpy.context.scene
cam, = [x for x in scene.objects if x.type == "CAMERA"]
scene.camera = cam
cam.data.sensor_fit = "VERTICAL"
cam.data.angle_y = spec["yfov"]
cam.data.clip_start = spec["znear"]
cam.data.clip_end = spec["zfar"]
scene.world = bpy.data.worlds.new("Black")
scene.world.color = (0, 0, 0)
# Blender 5.2 creates a linked Background whose default radiance is 0.05,
# independent of World.color. Check the active surface, not the viewport swatch.
output, = [n for n in scene.world.node_tree.nodes if n.type == "OUTPUT_WORLD" and n.is_active_output]
background = output.inputs["Surface"].links[0].from_node
if background.type != "BACKGROUND" or background.inputs["Color"].is_linked:
    raise ValueError("unexpected World graph")
background.inputs["Color"].default_value = (0, 0, 0, 1)
background.inputs["Strength"].default_value = 1
scene.render.engine = "CYCLES"
scene.render.resolution_x, scene.render.resolution_y = (160, 90) if args[2:] else (960, 540)
scene.render.resolution_percentage = 100
scene.render.image_settings.file_format = "OPEN_EXR"
if components:
    scene.render.image_settings.media_type = "MULTI_LAYER_IMAGE"
    scene.render.image_settings.file_format = "OPEN_EXR_MULTILAYER"
    layer = bpy.context.view_layer
    layer.use_pass_diffuse_indirect = True
    layer.use_pass_diffuse_color = True
    layer.use_pass_glossy_direct = True
    layer.use_pass_glossy_color = True
scene.render.image_settings.color_depth = "32"
scene.cycles.device = "CPU"
scene.cycles.use_denoising = False
scene.cycles.use_adaptive_sampling = False
scene.cycles.samples = 16384 if components or args[2:] == ["--fixture-convergence"] else 1024
scene.cycles.max_bounces = 4
bpy.context.view_layer.update()
config = dict(blender=bpy.app.version_string, source=source.name,
              sha256=hashlib.sha256(source.read_bytes()).hexdigest(),
              camera=[list(row) for row in cam.matrix_world], yfov=cam.data.angle_y,
              materials=len(bpy.data.materials), lights=sum(obj.type == "LIGHT" for obj in scene.objects),
              exposure=scene.view_settings.exposure, world=list(scene.world.color),
              background=list(background.inputs["Color"].default_value),
              strength=background.inputs["Strength"].default_value,
              samples=scene.cycles.samples, bounces=scene.cycles.max_bounces,
              denoised=scene.cycles.use_denoising, adaptive=scene.cycles.use_adaptive_sampling,
              device=scene.cycles.device)

def render_pair(folder, depth):
    scene.cycles.max_bounces = depth
    config["bounces"] = scene.cycles.max_bounces
    for seed in (4111, 12345):
        scene.cycles.seed = seed
        dest = folder / f"cycles-{seed}.exr"
        scene.render.filepath = str(dest)
        if 'FINISHED' not in bpy.ops.render.render(write_still=True):
            raise RuntimeError(str(dest))
        dest.with_suffix(".json").write_text(json.dumps(dict(config, seed=scene.cycles.seed,
            exr_sha256=hashlib.sha256(dest.read_bytes()).hexdigest()), indent=2))


if components:
    render_pair(root, 3)
elif depth_study:
    for depth in range(5):
        folder = root / str(depth)
        folder.mkdir()
        render_pair(folder, depth)
else:
    render_pair(root, 4)
