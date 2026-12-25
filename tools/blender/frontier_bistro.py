"""Run in Blender background mode with -- source.gltf output-directory [spp]."""
import json
import math
import shutil
import numpy as np
import sys
from pathlib import Path

args = sys.argv[sys.argv.index("--")+1:] if "--" in sys.argv else sys.argv[1:]
source = Path(args[0]).resolve()
out = Path(args[1]).resolve()
out.mkdir(parents=True, exist_ok=True)
doc = json.loads(source.read_text(encoding="utf8"))
# Both loaders use the PNG fallback. Preserve the texture IDs used by materials.
images = {}
for tex in doc["textures"]:
    if "extensions" in tex:
        tex["extensions"].pop("MSFT_texture_dds", None)
        if not tex["extensions"]:
            del tex["extensions"]
    idx = tex["source"]
    tex["source"] = images.setdefault(idx, len(images))
doc["images"] = [doc["images"][i] for i in images]
doc["extensionsUsed"] = [x for x in doc["extensionsUsed"] if x != "MSFT_texture_dds"]
for item in doc["images"] + doc["buffers"]:
    src = (source.parent/item["uri"]).resolve()
    dst = (out/item["uri"]).resolve()
    if not src.is_relative_to(source.parent) or not dst.is_relative_to(out) or src == dst:
        raise ValueError("Expected a separate destination and relative Bistro assets")
    dst.parent.mkdir(parents=True, exist_ok=True)
    if "--" not in sys.argv and src.suffix.lower()==".png":
        from PIL import Image
        with Image.open(src) as image:
            image.thumbnail((1024,1024), Image.Resampling.LANCZOS)
            image.save(dst, compress_level=1)
    elif not dst.exists():
        shutil.copyfile(src, dst)
if "--" not in sys.argv:
    sys.exit(0)

import bpy
from mathutils import Matrix, Vector
# Bistro ML contains non-finite tangents on degenerate UV charts. Repair
# only the benchmark copy, before either renderer reads it.
def attribute(index, width):
    a = doc["accessors"][index]
    v = doc["bufferViews"][a["bufferView"]]
    path = out/doc["buffers"][v["buffer"]]["uri"]
    offset = v.get("byteOffset",0)+a.get("byteOffset",0)
    assert a["componentType"]==5126 and v.get("byteStride",width*4)==width*4
    return np.memmap(path,mode="r+",offset=offset,dtype="<f4",shape=(a["count"],width))

for mesh in doc["meshes"]:
    for prim in mesh["primitives"]:
        attrs = prim["attributes"]
        if "TANGENT" not in attrs:
            continue
        tangents = attribute(attrs["TANGENT"],4)
        bad = ~np.isfinite(tangents).all(axis=1)
        if bad.any():
            normals = attribute(attrs["NORMAL"],3)[bad]
            axis = np.eye(3)[np.argmin(abs(normals),axis=1)]
            t = np.cross(normals,axis)
            tangents[bad,:3] = t/np.maximum(np.linalg.norm(t,axis=1,keepdims=True),1e-9)
            tangents[bad,3] = 1
            tangents.flush()
eye = Vector((-24.5, 1.65, 7))
target = Vector((-21, 1.15, 8.5))
back = (eye-target).normalized()
right = Vector((0,1,0)).cross(back).normalized()
rotation = Matrix((right,back.cross(right),back)).transposed().to_quaternion()
doc["cameras"] = [{"type":"perspective","perspective":{"yfov":math.radians(52),"znear":0.025,"zfar":500,"aspectRatio":16/9}}]
doc["scenes"][doc.get("scene",0)]["nodes"].append(len(doc["nodes"]))
doc["nodes"].append({"name":"West","camera":0,"translation":list(eye),"rotation":[rotation.x,rotation.y,rotation.z,rotation.w]})
fixture = out/"west.gltf"
fixture.write_text(json.dumps(doc),encoding="utf8")
bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.gltf(filepath=str(fixture))
scene = bpy.context.scene
scene.camera = next(x for x in scene.objects if x.type=="CAMERA")
scene.camera.data.sensor_fit = 'VERTICAL'
scene.camera.data.angle_y = math.radians(52)
scene.render.engine = 'CYCLES'
scene.render.resolution_x, scene.render.resolution_y = 960, 540
scene.render.resolution_percentage = 100
scene.cycles.samples = int(args[2]) if len(args)>2 else 64
scene.cycles.max_bounces = 4
scene.cycles.use_denoising = False
scene.cycles.use_adaptive_sampling = False
prefs = bpy.context.preferences.addons["cycles"].preferences
for backend in ("OPTIX","CUDA"):
    try:
        prefs.compute_device_type = backend
        prefs.refresh_devices()
    except TypeError:
        continue
    if any(d.type == backend for d in prefs.devices):
        for d in prefs.devices:
            d.use = d.type == backend
        scene.cycles.device = 'GPU'
        break
scene.world = bpy.data.worlds.new("Black")
scene.world.color = (0,0,0)
scene.render.image_settings.file_format = "OPEN_EXR"
scene.render.image_settings.color_depth = '32'
scene.render.filepath = str(out/"cycles.exr")
bpy.ops.render.render(write_still=True)
