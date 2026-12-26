bl_info = {"name": "MGIP Live", "author": "MGIP", "version": (0, 2, 5),
           "blender": (5, 2, 0), "category": "Render", "location": "Render Engine > MGIP"}

import ctypes as C
import hashlib
import json
import os
import time
import sys
from pathlib import Path

import bpy
import numpy as np
from bpy.app.handlers import persistent

P, I, S = C.c_void_p, C.c_int, C.c_char_p
_native_name = 'MGIPNative.dylib' if sys.platform == 'darwin' else 'MGIPNative.dll'
_sessions = {}
_library = None
_catalog = []
_properties = None
_undo = False


def load_library(path):
    global _library
    if _library:
        return _library
    dll = C.CDLL(str(Path(path).resolve()))
    for name, result, args in (
            ('schema', S, []), ('settings', I, [P, P, I]), ('statistics', S, [P]),
            ('create', P, [I, I]), ('destroy', None, [P]), ('error', S, []),
            ('begin', I, [P]), ('packed', I, [P, I, S, I]), ('node', I, [P, I, P]), ('light', I, [P, I, I, P]),
            ('material', I, [P, I, P, S]), ('mesh', I, [P, I, I, I, P, P, P, I, P]),
            ('deform', I, [P, I, I, P, P]), ('submit', I, [P, I, P]), ('poll', I, [P, I, P, C.c_size_t])):
        fn = getattr(dll, 'mg_' + name)
        fn.argtypes, fn.restype = args, result
    schema = dll.mg_schema()
    if not schema:
        raise RuntimeError(dll.mg_error().decode(errors='replace'))
    _catalog[:] = json.loads(schema)
    _library = dll
    return dll


def floats(values):
    return (C.c_float * len(values))(*values)


def camera(view, projection, t):
    return tuple(c for m in (view, projection) for col in m.col for c in col) + (t,)


def surface_bsdf(mat):
    tree = mat.node_tree
    if not tree:
        return None
    output = tree.get_output_node('ALL')
    if output:
        socket = output.inputs['Surface']
        visited = set()
        while socket.is_linked:
            node = socket.links[0].from_node
            if node.type == 'BSDF_PRINCIPLED':
                return node
            if node.type != 'REROUTE' or node in visited:
                break
            visited.add(node)
            socket = node.inputs[0]
    return next((n for n in tree.nodes if n.type == 'BSDF_PRINCIPLED'), None)


def material_data(mat):
    if not mat:
        return (0.8, 0.8, 0.8, 1, 0, 0.5, 0, 0, 0), ''
    node = surface_bsdf(mat)
    if not node:
        return (*mat.diffuse_color, mat.metallic, mat.roughness, 0, 0, 0), ''
    inputs = node.inputs
    color = inputs['Base Color']
    rgb = color.default_value[:3]
    path = ''
    if color.is_linked:
        image = getattr(color.links[0].from_node, 'image', None)
        if image and image.source == 'FILE':
            path = ('packed:' + image.name if image.packed_file else
                    bpy.path.abspath(image.filepath, library=image.library))
            rgb = (1, 1, 1)
    emission = [c * inputs['Emission Strength'].default_value for c in inputs['Emission Color'].default_value[:3]]
    return (*rgb, inputs['Alpha'].default_value, inputs['Metallic'].default_value,
            inputs['Roughness'].default_value, *emission), path


def read_array(items, field, columns, dtype=np.float32):
    data = np.empty(len(items) * columns, dtype=dtype)
    if data.size:
        items.foreach_get(field, data)
    return data.reshape(-1, columns)


def geometry(mesh):
    # Split at corners to preserve hard edges, UV seams and material boundaries.
    verts = read_array(mesh.vertices, 'co', 3)
    loops = read_array(mesh.loops, 'vertex_index', 1, np.int32).ravel()
    positions = verts[loops]
    normals = read_array(mesh.corner_normals, 'vector', 3)
    if len(normals) != len(loops):
        normals = read_array(mesh.vertices, 'normal', 3)[loops]
    layer = mesh.uv_layers.active
    uv = read_array(layer.uv, 'vector', 2) if layer else np.zeros((len(loops), 2), np.float32)
    uv[:, 1] = 1 - uv[:, 1]
    triangles = read_array(mesh.loop_triangles, 'loops', 3, np.int32)
    indices = read_array(mesh.loop_triangles, 'material_index', 1, np.int32).ravel()
    return positions, normals, uv, triangles, indices


def signature(arrays):
    h = hashlib.blake2b(digest_size=16)
    for a in arrays:
        h.update(a)
    return h.digest()


def transform(obj):
    t, q, scale = obj.matrix_world.decompose()
    return (*t, q.x, q.y, q.z, q.w, *scale)


def light_data(light):
    kind = {'SUN': 0, 'POINT': 1, 'SPOT': 2}.get(light.type)
    if kind is None:
        raise ValueError("MGIP supports Sun, Point and Spot")
    outer = getattr(light, 'spot_size', 0.0) * 0.5
    return kind, (*light.color, light.energy, outer * (1 - getattr(light, 'spot_blend', 0.0)), outer)


def redraw(self, context):
    for window in bpy.context.window_manager.windows:
        for area in window.screen.areas:
            if area.type in {'VIEW_3D', 'PROPERTIES', 'NODE_EDITOR'}:
                area.tag_redraw()


def environment_available():
    override = os.environ.get('MGIP_ENVIRONMENT_PATH')
    if override:
        return Path(override).is_file()
    relative = 'resources/texture/environment/lilienstein_4k.ktx2'
    return (Path(_library._name).parent / relative).is_file() or Path(relative).is_file()


def hmobile_default(settings, value, is_set):
    # Shared post effects follow the pipeline only until explicitly edited.
    return value if is_set else settings.pipeline == 'HMobile'


def make_properties():
    global _properties
    annotations = {}
    for field in _catalog:
        key = field['key']
        common = dict(name=field['label'], update=redraw)
        default = field['default']
        # Provide reflections even for imported scenes without lights. Explicit
        # values saved in a .blend (including zero) override this RNA default.
        if key == 'pt_sky' and sys.platform == 'darwin' and environment_available():
            default = 0.5
        if key == 'preview_sun':
            default = True
        if key in {'taa', 'bloom', 'gtao', 'ssr'}:
            common['get_transform'] = hmobile_default
        if field['kind'] == 'bool':
            prop = bpy.props.BoolProperty(default=bool(default), **common)
        elif field['key'] in ('pt_samples', 'pt_bounces', 'pt_seed', 'pt_block', 'rt_samples', 'rt_bounces'):
            prop = bpy.props.IntProperty(default=int(default), min=int(field['min']), max=int(field['max']), **common)
        elif field['kind'] == 'float':
            prop = bpy.props.FloatProperty(default=default, min=field['min'], max=field['max'], **common)
        else:
            items = [(item['name'], item['name'] if item['available'] else item['name'] + ' (unavailable)',
                      item.get('backend', ''), item['value']) for item in field['options']]
            prop = bpy.props.EnumProperty(items=items, default=items[int(default)][0], **common)
        annotations[key] = prop
    _properties = type("MGIPRenderSettings", (bpy.types.PropertyGroup,),
                       {"__annotations__": annotations, "__module__": __name__})
    bpy.utils.register_class(_properties)
    bpy.types.Scene.mgip_render = bpy.props.PointerProperty(type=_properties)


def selection(settings):
    selector = next(f for f in _catalog if f['key'] == 'pipeline')
    return next(item for item in selector['options'] if item['name'] == settings.pipeline)


def settings_snapshot(scene):
    settings = scene.mgip_render
    result = []
    for field in _catalog:
        if ((field['pipeline'] and field['pipeline'] != settings.pipeline) or
                (field['parent'] and not getattr(settings, field['parent']))):
            result.append(field['default'])
            continue
        value = getattr(settings, field['key'])
        if field['kind'] == 'enum':
            value = next(item['value'] for item in field['options'] if item['name'] == value)
        result.append(float(value))
    return tuple(result)


class MGIP_PT_features(bpy.types.Panel):
    bl_label = "MGIP"
    bl_idname = "MGIP_PT_features"
    bl_space_type = 'PROPERTIES'
    bl_region_type = 'WINDOW'
    bl_context = 'render'

    @classmethod
    def poll(cls, context):
        return context.scene.render.engine == 'MGIP_NATIVE'

    def draw(self, context):
        if not _properties:
            self.layout.label(text='Select MGIPNative in add-on preferences', icon='ERROR')
            return
        settings = context.scene.mgip_render
        pipeline = selection(settings)
        session = next(iter(_sessions.values()), None)
        info = session.stats if session else {}
        groups = {}
        for field in _catalog:
            if field['pipeline'] and field['pipeline'] != settings.pipeline:
                continue
            if field['key'] in {'probe_cascade', 'probe_brightness'} and settings.debug_view != 'Probes':
                continue
            group = field['group']
            if group not in groups:
                box = groups[group] = self.layout.box()
                box.label(text=group)
            row = groups[group].row()
            row.enabled = (not field['parent'] or bool(getattr(settings, field['parent'])))
            if info.get('pipeline') == settings.pipeline and info.get(field['key']) is False:
                row.enabled = False
            if field['key'] == 'probe_multi_bounce' and (settings.rtgi or settings.rtao or settings.direct):
                row.enabled = False
            if field['key'] == 'probe_gi' and (settings.rtgi or settings.rtao or settings.direct):
                row.enabled = False
                groups[group].label(text='Screen ray passes override DDGI', icon='INFO')
            row.prop(settings, field['key'])
            if field['key'] == 'debug_view' and settings.debug_view == 'Probes':
                hint = probe_hint(settings, info)
                if hint:
                    groups[group].label(text=hint, icon='INFO')
            if field['key'] == 'pt_sky' and settings.pt_sky > 0 and not environment_available():
                groups[group].label(text='HDR environment missing', icon='ERROR')
        if not pipeline['available']:
            self.layout.label(text=pipeline['backend'] + ' unavailable in this build', icon='ERROR')
        if session and session.error:
            self.layout.label(text=session.error, icon='ERROR')
        if info and settings.stats:
            box = self.layout.box()
            box.label(text=f"{info['pipeline']} / {info['backend']}  {info['width']} x {info['height']}")
            if info['pipeline'] == 'HMobile':
                box.label(text=info['mode'] + (' + Preview Sun' if info.get('preview_sun_active') else ''))
            box.label(text=f"Frame {info['revision']}   {info['frame_ms']:.2f} ms incl. readback")
            box.label(text=f"{info['nodes']} nodes   {info['primitives']} primitives")
            box.label(text=f"{info['materials']} materials   {info['textures']} textures")


class Session:
    def __init__(self, dll, width, height):
        self.dll = dll
        self.handle = dll.mg_create(width, height)
        if not self.handle:
            raise RuntimeError(dll.mg_error().decode(errors='replace'))
        self.width, self.height = width, height
        self.pixels = np.empty((height, width, 4), np.uint8)
        self.rev = self.shown = self.builds = self.patches = 0
        self.refinements = 0
        self.camera = None
        self.last_settings = None
        self.stats = {}
        self.names = None
        self.building = False
        self.audit = False
        self.geometry_dirty = set()
        self.edited_meshes = set()
        self.undo_pending = False
        self.mesh_ids = {}
        self.overrides = set()
        self.inspected = 0
        self.recent = set()
        self.changed = set()
        self.material_dirty = False
        self.checks = []
        self.error = ''
        self.texture = None
        self.texture_rev = self.presented_rev = 0
        self.last_draw = time.monotonic()

    def close(self):
        if self.handle:
            self.dll.mg_destroy(self.handle)
            self.handle = None
        self.texture = None

    def call(self, op, *args):
        result = getattr(self.dll, 'mg_' + op)(self.handle, *args)
        if result < 0:
            raise RuntimeError(self.dll.mg_error().decode(errors='replace'))
        return result

    def observe(self, graph):
        for change in graph.updates:
            item = change.id
            if isinstance(item, bpy.types.Object):
                if item.type not in {'MESH', 'LIGHT'}:
                    continue
                self.changed.add(item.name_full)
                if change.is_updated_geometry and item.type == 'MESH':
                    self.geometry_dirty.add(item.name_full)
                if change.is_updated_shading:
                    self.material_dirty = True
                if not change.is_updated_transform:
                    self.audit = True
            elif isinstance(item, (bpy.types.Material, bpy.types.NodeTree)):
                self.material_dirty = True
            elif isinstance(item, (bpy.types.Collection, bpy.types.Scene, bpy.types.Light)):
                self.audit = True

    @staticmethod
    def evaluated(graph, name):
        obj = bpy.data.objects.get(name)
        return obj.evaluated_get(graph) if obj else None

    def objects(self, graph):
        return tuple(sorted(o.name_full for o in graph.objects if o.type in {'MESH', 'LIGHT'}
                            and o.original.visible_get(view_layer=graph.view_layer)))

    def restart(self, names):
        self.call('begin')
        self.names = names
        self.ids = {name: i for i, name in enumerate(names)}
        self.topology = {}
        self.deformed = False
        self.poses, self.lights, self.slots, self.hashes = {}, {}, {}, {}
        self.materials, self.values = {}, {}
        self.packed = set()
        self.cursor = 0
        self.building = True
        self.checks.clear()
        self.changed.clear()
        self.geometry_dirty.clear()
        self.material_dirty = False
        self.audit = False
        self.primitives = 0

    def material(self, mat):
        key = mat.name_full if mat else ''
        if key not in self.materials:
            index = len(self.materials)
            self.materials[key] = index
            value, path = self.values[key] = material_data(mat)
            self.call('material', index, floats(value), path.encode())
            if path.startswith('packed:') and path not in self.packed:
                payload = bpy.data.images[path[7:]].packed_file.data
                self.call('packed', index, payload, len(payload))
                self.packed.add(path)
        return self.materials[key]

    def add(self, obj):
        name = obj.name_full
        index = self.ids[name]
        pose = self.poses[name] = transform(obj)
        self.call('node', index, floats(pose))
        if obj.type == 'LIGHT':
            kind, value = self.lights[name] = light_data(obj.data)
            self.call('light', index, kind, floats(value))
            return
        if any(s.link == 'OBJECT' for s in obj.material_slots):
            self.overrides.add(name)
        else:
            self.overrides.discard(name)
        slots = [s.material for s in obj.material_slots]
        self.slots[name] = tuple(m.name_full if m else '' for m in slots)
        arrays = geometry(obj.data)
        self.hashes[name] = signature(arrays)
        self.topology[name] = signature(arrays[2:])
        self.mesh_ids[name] = obj.original.data.session_uid
        pos, normal, uv, tris, materials = arrays
        for slot in np.unique(materials):
            mat = slots[slot] if 0 <= slot < len(slots) else None
            selected = tris[materials == slot]
            self.call('mesh', index, self.material(mat), len(pos), pos.ctypes.data,
                      normal.ctypes.data, uv.ctypes.data, selected.size, selected.ctypes.data)
            self.primitives += 1

    def submit(self, view, *, refine=False):
        self.refinements = self.refinements + 1 if refine else 0
        self.rev += 1
        self.camera = view
        self.call('settings', floats(self.options), len(self.options))
        self.call('submit', self.rev, floats(view))
        self.last_settings = self.options

    def sync(self, graph, view):
        # No evaluated Blender reference survives the callback, including across undo.
        self.options = settings_snapshot(graph.scene.original)
        deadline = time.perf_counter() + 0.005
        settings = graph.scene.original.mgip_render
        hybrid = settings.pipeline == 'Frontier' and settings.frontier_mode == 'HybridRT'
        if getattr(self, 'deformed', False) and not hybrid:
            # Raster shadows and other pipelines own independent geometry.
            self.restart(self.objects(graph))
        recovering = self.undo_pending
        if self.undo_pending:
            # Blender invalidates evaluated geometry for unrelated objects on undo.
            # Recheck edited meshes, plus the active edit target, against live data.
            if self.hashes and self.geometry_dirty.issuperset(self.hashes):
                self.geometry_dirty.intersection_update(self.edited_meshes)
            self.geometry_dirty.update(self.edited_meshes)
            self.undo_pending = False
        if self.names is None or self.audit or len(bpy.data.objects) != self.count:
            names = self.objects(graph)
            self.count = len(bpy.data.objects)
            if self.names != names:
                self.restart(names)
            elif self.audit:
                self.changed.update(names)
            self.audit = False
        # bpy.data.objects.get + evaluated_get per object can dominate a
        # large undo in a live viewport. Build one callback-local lookup.
        batch = ({obj.name_full: obj for obj in graph.objects
                  if obj.type in {'LIGHT', 'MESH'}} if len(self.changed) > 64 else None)
        if self.building:
            while self.cursor < len(self.names):
                obj = self.evaluated(graph, self.names[self.cursor])
                if obj is None:
                    self.names = None
                    return
                self.add(obj)
                self.cursor += 1
                if time.perf_counter() > deadline:
                    return
            if not self.primitives:
                self.error = "No visible triangles"
                return
            self.building = False
            self.builds += 1
            self.submit(view)
            return
        changed = False
        if self.geometry_dirty:
            self.checks.extend(self.geometry_dirty)
            self.geometry_dirty.clear()
        while self.checks and time.perf_counter() < deadline:
            name = self.checks.pop()
            obj = self.evaluated(graph, name)
            self.inspected += 1
            if name not in self.hashes:
                continue
            arrays = geometry(obj.data) if obj and obj.type == 'MESH' else None
            digest = signature(arrays) if arrays else None
            if digest != self.hashes[name]:
                if (hybrid and arrays and len(arrays[0]) and self.shown and not self.building and
                        self.stats.get("mode") == "HybridRT" and
                        (obj.data.shape_keys or obj.original.data.shape_keys or
                         any(m.type == 'ARMATURE' for m in obj.modifiers)) and
                        signature(arrays[2:]) == self.topology[name]):
                    pos, normals = arrays[:2]
                    self.call('deform', self.ids[name], len(pos), pos.ctypes.data, normals.ctypes.data)
                    self.hashes[name] = digest
                    self.edited_meshes.add(name)
                    self.deformed = changed = True
                    continue
                self.edited_meshes.add(name)
                self.restart(self.objects(graph))
                return
        if self.material_dirty:
            for key, index in self.materials.items():
                if not key:
                    continue
                mat = bpy.data.materials.get(key)
                if mat is None:
                    self.restart(self.objects(graph))
                    return
                value, path = material_data(mat)
                if path != self.values[key][1]:
                    self.restart(self.objects(graph))
                    return
                if value != self.values[key][0]:
                    self.call('material', index, floats(value), path.encode())
                    self.values[key] = value, path
                    changed = True
            self.material_dirty = False
        priority = self.recent & self.changed if recovering else set()
        if batch is not None:
            deadline = time.perf_counter() + 0.005
        moved = set()
        while self.changed:
            if priority:
                name = priority.pop()
                self.changed.remove(name)
            else:
                name = self.changed.pop()
            if name not in self.ids:
                continue
            obj = batch.get(name) if batch is not None else self.evaluated(graph, name)
            if not obj:
                self.names = None
                return
            index = self.ids[name]
            pose = transform(obj)
            if self.poses[name] != pose:
                self.call('node', index, floats(pose))
                self.poses[name] = pose
                moved.add(name)
                changed = True
            if obj.type == 'LIGHT':
                kind, value = light_data(obj.data)
                if (kind, value) != self.lights.get(name):
                    self.call('light', index, kind, floats(value))
                    self.lights[name] = kind, value
                    changed = True
            elif obj.type != 'MESH' or self.mesh_ids.get(name) != obj.original.data.session_uid:
                self.restart(self.objects(graph))
                return
            else:
                slots = ((s.material for s in obj.material_slots)
                         if name in self.overrides or batch is None else obj.data.materials)
                if self.slots.get(name) != tuple(mat.name_full if mat else '' for mat in slots):
                    self.restart(self.objects(graph))
                    return
            if time.perf_counter() > deadline:
                break
        if moved:
            self.recent = moved
        if changed:
            self.patches += 1
        if changed or view != self.camera or self.options != self.last_settings:
            self.submit(view)

    def poll(self):
        rev = self.call('poll', self.shown, self.pixels.ctypes.data, self.pixels.nbytes)
        if rev:
            self.shown = rev
            self.stats = json.loads(self.dll.mg_statistics(self.handle))
            if not bpy.app.background:
                for area in bpy.context.screen.areas:
                    if area.type in {'PROPERTIES', 'NODE_EDITOR'}:
                        area.tag_redraw()
        return rev

    def busy(self):
        return (self.names is None or self.building or self.rev != self.shown or self.audit
                or self.changed or self.geometry_dirty or self.checks or self.material_dirty)


def library_path(context):
    package = context.preferences.addons.get(__name__)
    path = package.preferences.library if package else ''
    return bpy.path.abspath(path) if path else str(Path(__file__).with_name(_native_name))


def load_preferences(self, context):
    if not _properties and self.library:
        load_library(bpy.path.abspath(self.library))
        make_properties()


class MGIPPreferences(bpy.types.AddonPreferences):
    bl_idname = __name__
    library: bpy.props.StringProperty(name=_native_name, subtype='FILE_PATH', update=load_preferences)

    def draw(self, context):
        self.layout.prop(self, 'library')


def present_viewport(key, revision):
    # A redraw tagged inside view_draw can be consumed by the current draw.
    # Resolve the region again after returning to Blender's event loop.
    session = _sessions.get(key)
    if not session or session.texture_rev != revision:
        return
    for window in bpy.context.window_manager.windows:
        for area in window.screen.areas:
            if area.type == 'VIEW_3D' and any(r.as_pointer() == key for r in area.regions):
                area.tag_redraw()
                # Give the compositor a second tick to present the new texture.
                if session.presented_rev != revision:
                    session.presented_rev = revision
                    return 0.1
                return


class MGIPEngine(bpy.types.RenderEngine):
    bl_idname = 'MGIP_NATIVE'
    bl_label = 'MGIP'
    bl_use_preview = False
    # Keep Shader Editor bound to the active material’s standard Principled tree.
    bl_use_shading_nodes_custom = False

    def view_update(self, context, depsgraph):
        # The persistent depsgraph handler queues each evaluated change once.
        if not _undo:
            self.tag_redraw()

    def view_draw(self, context, depsgraph):
        if _undo:
            return
        import gpu
        from gpu_extras.presets import draw_texture_2d
        region = context.region
        key = region.as_pointer()
        session = _sessions.get(key)
        try:
            if not _properties:
                self.update_stats("MGIP", "Choose a native library in preferences")
                return
            pipeline = selection(context.scene.mgip_render)
            if not pipeline['available']:
                self.update_stats("MGIP", pipeline['backend'] + ' unavailable')
                return
            if session and session.error and session.last_settings != settings_snapshot(context.scene):
                session.close()
                del _sessions[key]
                session = None
            if session is None:
                scale = min(1, 2048 / max(region.width, region.height))
                session = Session(load_library(library_path(context)), max(16, int(region.width * scale)),
                                  max(16, int(region.height * scale)))
                _sessions[key] = session
            session.last_draw = time.monotonic()
            if session.error:
                self.update_stats("MGIP", session.error)
                return
            rv = context.region_data
            session.sync(depsgraph, camera(rv.view_matrix, rv.window_matrix, context.scene.frame_current_final))
            session.poll()
            updated = session.shown and session.texture_rev != session.shown
            if updated:
                data = np.ascontiguousarray(session.pixels[::-1], dtype=np.float32)
                data *= 1.0 / 255
                buffer = gpu.types.Buffer('FLOAT', data.size, data.ravel())
                session.texture = gpu.types.GPUTexture((session.width, session.height), format='RGBA8', data=buffer)
                session.texture_rev = session.shown
            if session.texture:
                draw_texture_2d(session.texture, (0, 0), region.width, region.height)
            # Advance the temporal buffers only after the latest edit is visible.
            # Keep at most one refinement in flight and stop when the view settles.
            # Allow three 10-frame sweeps for light to propagate after an edit.
            limit = 29 if session.stats.get('probe_multi_bounce_active') else 12
            if (updated and not session.busy() and session.refinements < limit
                    and session.stats.get('pipeline') == 'HMobile'
                    and session.stats.get('mode') in {'HybridRT', 'RT DDGI'}
                    and context.scene.mgip_render.debug_view in {'Shaded', 'Probes', 'DDGI Irradiance', 'DDGI Visibility', 'DDGI Cascades'}):
                session.submit(session.camera, refine=True)
            if updated and not session.busy():
                revision = session.texture_rev
                bpy.app.timers.register(lambda: present_viewport(key, revision), first_interval=0.05)
            if session.busy():
                self.tag_redraw()
        except Exception as error:
            if session:
                session.error = str(error)
            self.update_stats("MGIP", str(error))
            print('MGIP viewport:', error, flush=True)


@persistent
def before_undo(*args):
    global _undo
    _undo = True


@persistent
def after_undo(*args):
    global _undo
    _undo = False
    for session in _sessions.values():
        session.audit = session.material_dirty = session.undo_pending = True
        active = bpy.context.active_object
        if active and active.type == 'MESH' and active.mode == 'EDIT':
            session.edited_meshes.add(active.name_full)
        if session.building:
            session.names = None
    for area in bpy.context.screen.areas if bpy.context.screen else ():
        if area.type == 'VIEW_3D':
            area.tag_redraw()


@persistent
def updates(scene, graph):
    if not _undo:
        for session in _sessions.values():
            session.observe(graph)
        if any(s.material_dirty for s in _sessions.values()):
            redraw(None, None)


@persistent
def close_all(*args):
    global _undo
    _undo = False
    while _sessions:
        _sessions.popitem()[1].close()


handlers = [(bpy.app.handlers.load_pre, close_all),
            (bpy.app.handlers.exit_pre, close_all),
            (bpy.app.handlers.undo_pre, before_undo), (bpy.app.handlers.redo_pre, before_undo),
            (bpy.app.handlers.undo_post, after_undo), (bpy.app.handlers.redo_post, after_undo),
            (bpy.app.handlers.depsgraph_update_post, updates)]


def rendered_sessions(screen):
    for area in screen.areas:
        if area.type == 'VIEW_3D' and area.spaces.active.shading.type == 'RENDERED':
            for region in area.regions:
                session = _sessions.get(region.as_pointer())
                if session and not session.building and not session.error:
                    yield area, session


def watch_shader_edits():
    # Slider interaction can coalesce depsgraph notifications. Compare only
    # visible shader editors, keeping no RNA references across callbacks.
    if _undo or not _sessions:
        return 0.25
    for window in bpy.context.window_manager.windows:
        if window.scene.render.engine != 'MGIP_NATIVE':
            continue
        for editor in window.screen.areas:
            if editor.type != 'NODE_EDITOR' or editor.spaces.active.tree_type != 'ShaderNodeTree':
                continue
            mat = editor.spaces.active.id
            if not isinstance(mat, bpy.types.Material):
                continue
            for area, session in rendered_sessions(window.screen):
                last = session.values.get(mat.name_full)
                if last is not None and material_data(mat) != last:
                    session.material_dirty = True
                    area.tag_redraw()
    return 0.1


def probe_hint(settings, info):
    if settings.pipeline != 'HMobile':
        return 'Select HMobile for probes'
    if not settings.probe_gi:
        return 'Enable DDGI (RT probes)'
    if settings.rtgi or settings.rtao or settings.direct:
        return 'Disable RTGI, RTAO and Direct lighting'
    if info.get('pipeline') == 'HMobile' and not info.get('probe_gi', True):
        return 'RT probes unavailable'
    return ''


def draw_probe_controls(self, context):
    if (not _properties or context.scene.render.engine != 'MGIP_NATIVE'
            or context.space_data.shading.type != 'RENDERED'):
        return
    settings = context.scene.mgip_render
    if settings.pipeline != 'HMobile':
        return
    row = self.layout.row(align=True)
    row.prop_enum(settings, 'debug_view', 'Probes', text='Probes', icon='LIGHTPROBE_VOLUME')
    if settings.debug_view == 'Probes':
        row.prop_enum(settings, 'debug_view', 'Shaded', text='Shaded')
        hint = probe_hint(settings, {})
        if hint:
            row.label(text=hint, icon='INFO')
        else:
            row.prop(settings, 'probe_cascade', text='')


def draw_material_status(self, context):
    if context.scene.render.engine != 'MGIP_NATIVE' or context.space_data.tree_type != 'ShaderNodeTree':
        return
    if not _properties:
        return
    self.layout.prop(context.scene.mgip_render, 'debug_view', text='MGIP')
    mat = context.space_data.id
    if not isinstance(mat, bpy.types.Material):
        return
    session = next((s for _, s in rendered_sessions(context.screen)
                    if mat.name_full in s.values), None)
    if not session:
        self.layout.label(text='MGIP: material not in rendered view')
        return
    node = surface_bsdf(mat)
    if node and node.inputs['Roughness'].is_linked:
        self.layout.label(text='MGIP: linked roughness unsupported', icon='ERROR')
        return
    value = node.inputs['Roughness'].default_value if node else mat.roughness
    sent = session.values[mat.name_full][0][5]
    self.layout.label(text=f'Roughness {value:.3f} → {sent:.3f}   Frame {session.shown}/{session.rev}')


def retire_closed_views():
    if not _undo and _sessions:
        regions = {r.as_pointer() for window in bpy.context.window_manager.windows
                   for area in window.screen.areas if area.type == 'VIEW_3D'
                   and area.spaces.active.shading.type == 'RENDERED'
                   and window.scene.render.engine == 'MGIP_NATIVE'
                   for r in area.regions if r.type == 'WINDOW'}
        for key, session in list(_sessions.items()):
            if key not in regions and time.monotonic() - session.last_draw > 2:
                _sessions.pop(key).close()
    return 1.0


def register():
    for cls in (MGIPPreferences, MGIPEngine):
        bpy.utils.register_class(cls)
    if not _library:
        path = library_path(bpy.context)
        if Path(path).is_file():
            load_library(path)
    if _library:
        make_properties()
    bpy.utils.register_class(MGIP_PT_features)
    bpy.types.VIEW3D_HT_header.append(draw_probe_controls)
    bpy.types.NODE_HT_header.append(draw_material_status)
    for collection, callback in handlers:
        collection.append(callback)
    if not bpy.app.background:
        bpy.app.timers.register(retire_closed_views, persistent=True)
        bpy.app.timers.register(watch_shader_edits, persistent=True)


def unregister():
    global _properties
    bpy.types.VIEW3D_HT_header.remove(draw_probe_controls)
    bpy.types.NODE_HT_header.remove(draw_material_status)
    if bpy.app.timers.is_registered(watch_shader_edits):
        bpy.app.timers.unregister(watch_shader_edits)
    if bpy.app.timers.is_registered(retire_closed_views):
        bpy.app.timers.unregister(retire_closed_views)
    close_all()
    for collection, callback in handlers:
        collection.remove(callback)
    bpy.utils.unregister_class(MGIP_PT_features)
    if _properties:
        del bpy.types.Scene.mgip_render
        bpy.utils.unregister_class(_properties)
        _properties = None
    for cls in (MGIPEngine, MGIPPreferences):
        bpy.utils.unregister_class(cls)
