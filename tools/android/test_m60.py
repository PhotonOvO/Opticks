import math
import tempfile
from bake_camera import bake
import unittest
from pathlib import Path

from check_m60_spirv import (check_fixed_world, check_fullscreen_write, check_gbuffer_draws, check_index_ranges, check_mdi_textures,
                             check_material_order, check_opaque_instances, check_precision, check_tile_lighting,
                             check_tile_varyings)
from m60 import correlate, frame_metrics, score
from m60_device import parse
from report_m60 import audit


class FullscreenWriteTests(unittest.TestCase):
    shader = """OpEntryPoint Fragment %main "resolve" %uv %out
OpDecorate %uv Location 0
OpDecorate %out Location 0
%out = OpVariable %_ptr_Output_v4float Output
%main = OpFunction %void None %fn
%start = OpLabel
OpBranchConditional %cond %sky %surface
%sky = OpLabel
OpStore %out %env
OpBranch %exit
%surface = OpLabel
OpSwitch %mode %paint 0 %paint 1 %paint
        %paint = OpLabel
OpStore %out %color
OpBranch %exit
%exit = OpLabel
OpReturn
OpFunctionEnd"""

    def test_full_store_must_cover_both_paths(self):
        check_fullscreen_write(self.shader, "resolve")
        for before, after in (("OpStore %out %env", "OpStore %outMask %env"),
                              ("0 %paint", "0 %exit"), ("1 %paint", "1 %exit"),
                              ("%mode %paint", "%mode %exit"), ("Output_v4float", "Output_v3float"),
                              ('"resolve" %uv %out', '"resolve" %uv')):
            with self.subTest(after=after), self.assertRaises(ValueError):
                check_fullscreen_write(self.shader.replace(before, after), "resolve")

    def test_mask_and_discard_even_after_store(self):
        for instruction in ("OpKill", "OpTerminateInvocation", "OpDemoteToHelperInvocationEXT",
                            "%x = OpFunctionCall %void %foo"):
            with self.subTest(op=instruction), self.assertRaises(ValueError):
                check_fullscreen_write(self.shader.replace("OpReturn", instruction), "resolve")
        with self.assertRaises(ValueError):
            check_fullscreen_write(self.shader.replace('%uv %out', '%uv %out %mask')
                                   + '\nOpDecorate %mask BuiltIn SampleMask', "resolve")


class PresentationTests(unittest.TestCase):
    def test_split_surface_uses_only_the_game_buffer(self):
        from m60 import presentation_layers
        root = "com.vkdemo/com.opticks.playback.PlaybackActivity#31"
        scene = "SurfaceView[com.vkdemo/com.opticks.playback.PlaybackActivity](BLAST)#36"
        names = [root, "Background for " + scene, scene.replace("vkdemo/", "vkdemo.test/")]
        self.assertEqual(presentation_layers(names, "com.vkdemo"), [root])
        self.assertEqual(presentation_layers(names + [scene], "com.vkdemo"), [scene])
        second = scene.replace("#36", "#37")
        self.assertEqual(presentation_layers(names + [scene, second], "com.vkdemo"), [scene, second])

    def test_playback_layer_scope(self):
        from m60 import native_layer
        for name in ("android.app.NativeActivity", "com.opticks.playback.PlaybackActivity"):
            self.assertTrue(native_layer("com.vkdemo/" + name + "#41", "com.vkdemo"))
            self.assertFalse(native_layer("com.vkdemo.special/" + name + "#41", "com.vkdemo"))
            self.assertFalse(native_layer("com.vkdemo/" + name + "Other#41", "com.vkdemo"))

    def test_only_combined_path_reads_panel_rotation(self):
        from check_m60_spirv import check_panel_rotation
        regular = 'OpEntryPoint Vertex %v "vertexMain" %position'
        panel = (regular + '\nOpEntryPoint Vertex %p "vertexPanelMain" %position %angle\n'
                 'OpDecorate %angle BuiltIn BaseInstance')
        check_panel_rotation(regular, enabled=False)
        check_panel_rotation(panel, enabled=True)
        for module, enabled in ((regular, True), (panel, False),
                                (panel.replace("%position %angle", "%position"), True),
                                (panel.replace("BaseInstance", "InstanceIndex"), True)):
            with self.assertRaises(ValueError):
                check_panel_rotation(module, enabled=enabled)


class PrecisionTests(unittest.TestCase):
    def test_material_order_guards_object_index(self):
        asm = """OpEntryPoint GLCompute %orderOpaqueMain "orderOpaqueMain" %materialOffsets
%materialOffsets = OpVariable %arrayPointer Workgroup
%orderOpaqueMain = OpFunction %void None %type
OpUGreaterThanEqual %bool %count %uint_256
OpULessThanEqual %bool %base %uint_8192
OpShiftLeftLogical %uint %tag %uint_29
OpShiftRightLogical %uint %key %uint_29
OpBitwiseAnd %uint %id %uint_8191
OpFunctionEnd"""
        check_material_order("", enabled=False)
        check_material_order(asm, enabled=True)
        with self.assertRaises(ValueError):
            check_material_order(asm, enabled=False)
        for token in ("orderOpaqueMain", "Workgroup", "8192", "8191", "256", "29"):
            with self.subTest(token=token), self.assertRaises(ValueError):
                check_material_order(asm.replace(token, "unused"), enabled=True)

    def test_fixed_world_defaults_to_general_vertex_shader(self):
        shader = """OpDecorate %fixedWorld SpecId 22
%fixedWorld = OpSpecConstant %uint 0
%vertexMdiMain = OpFunction %void None %145
%cond = OpINotEqual %bool %fixedWorld %uint_0
OpFunctionEnd"""
        check_fixed_world("", enabled=False)
        check_fixed_world(shader, enabled=True)
        with self.assertRaises(ValueError):
            check_fixed_world(shader, enabled=False)
        for invalid in ("", shader.replace("22", "21"), shader.replace("%uint 0", "%uint 1"),
                        shader.replace("vertexMdiMain", "fragmentMdiMain"), shader + "\n" + shader):
            with self.assertRaises(ValueError):
                check_fixed_world(invalid, enabled=True)

    def test_instance_lookup_is_vertex_only_and_relative_to_base(self):
        shader = """OpEntryPoint Vertex %main "vertexMdiMain" %instanceMap
OpEntryPoint Fragment %frag "fragmentOpaqueMain" %textures
OpDecorate %instanceMap DescriptorSet 2
OpDecorate %instanceMap Binding 2
OpDecorate %groupedOpaque SpecId 21
%first = OpLoad %int %gl_BaseInstance
%current = OpLoad %int %gl_InstanceIndex
%index = OpISub %int %current %first
"""
        check_opaque_instances(shader, enabled=True)
        check_opaque_instances("", enabled=False)
        for source, target in (("Binding 2", "Binding 3"), ("SpecId 21", "SpecId 11"),
                               ("%current %first", "%first %current"), ("%textures", "%instanceMap")):
            with self.assertRaises(ValueError):
                check_opaque_instances(shader.replace(source, target), enabled=True)
        with self.assertRaises(ValueError):
            check_opaque_instances(shader, enabled=False)

    def test_lighting_gather_type_and_attachment_order(self):
        load = "OpImageRead %type %image %coord\n"
        branch = "OpBranchConditional %sky %yes %no\n"
        prefix = ('OpEntryPoint Fragment %hdr "fragmentHdrMain"\n'
                  '%hdr = OpFunction %void None %type\n')
        for early in (True, False):
            inputs = load * 4 + branch if early else load + branch + load * 3
            for compare in (True, False):
                op = "OpImageDrefGather " if compare else "OpImageGather "
                asm = prefix + inputs + (op + "%type\n") * 8 + "OpFunctionEnd\n"
                check_tile_lighting(asm, early=early, compare=compare)
                for bad in (asm.replace(load, "", 1), asm.replace(op, "", 1),
                            asm.replace(branch, ""), asm.replace(op, "OpNop ")):
                    with self.assertRaises(ValueError):
                        check_tile_lighting(bad, early=early, compare=compare)
                with self.assertRaisesRegex(ValueError, "order"):
                    check_tile_lighting(asm, early=not early, compare=compare)
                with self.assertRaisesRegex(ValueError, "gathers"):
                    check_tile_lighting(asm, early=early, compare=not compare)

    def test_draw_uniform_textures(self):
        asm = ("OpDecorate %base BuiltIn BaseInstance\nOpDecorate %p0 NonUniform\n"
               "%vertexMdiMain = OpFunction %void None %type\n"
               "%id = OpLoad %int %base\nOpFunctionEnd\n")
        for i, name in enumerate(("fragmentMain", "fragmentMdiMain", "fragmentOpaqueMain")):
            asm += (f"%{name} = OpFunction %void None %type\n"
                    f"%p{i} = OpAccessChain %type %inTexture %index\nOpFunctionEnd\n")
        check_mdi_textures(asm, uniform=True)
        check_mdi_textures(asm + "OpDecorate %p1 NonUniform\nOpDecorate %p2 NonUniform\n", uniform=False)
        for change, message in ((asm.replace("BaseInstance", "InstanceIndex"), "BaseInstance"),
                                (asm.replace("OpLoad %int %base", "OpLoad %int %other"), "BaseInstance"),
                                (asm.replace("%p0 NonUniform", "%unused NonUniform"), "fragmentMain"),
                                (asm + "OpDecorate %p1 NonUniform\n", "fragmentMdiMain"),
                                (asm.replace("%p2 = OpAccessChain", "%p2 = OpNop"), "fragmentOpaqueMain")):
            with self.assertRaisesRegex(ValueError, message):
                check_mdi_textures(change, uniform=True)

    def test_alpha_base_only_keeps_other_texture_lookups_nonuniform(self):
        asm = ("OpDecorate %base BuiltIn BaseInstance\n"
               "OpDecorate %alpha SpecId 0\n"
               "%vertexMdiMain = OpFunction %void None %type\n"
               "%id = OpLoad %int %base\nOpFunctionEnd\n")
        for name, slots in (("fragmentMain", ["legacy"]), ("fragmentOpaqueMain", ["opaque"])):
            asm += f"%{name} = OpFunction %void None %type\n"
            for slot in slots:
                asm += f"%{slot} = OpAccessChain %type %inTexture %index\n"
            asm += "OpFunctionEnd\n"
        asm += ("%fragmentMdiMain = OpFunction %void None %type\n"
                "OpBranchConditional %alpha %cutout %other\n"
                "%other = OpLabel\n%fallback = OpAccessChain %type %inTexture %baseIndex\nOpBranch %join\n"
                "%cutout = OpLabel\n%diffuse = OpAccessChain %type %inTexture %baseIndex\nOpBranch %join\n"
                "%join = OpLabel\n%normal = OpAccessChain %type %inTexture %normalIndex\nOpFunctionEnd\n")
        for slot in ("legacy", "opaque", "fallback", "normal"):
            asm += f"OpDecorate %{slot} NonUniform\n"
        check_mdi_textures(asm, uniform=False, alpha_base=True)
        for change, entry in ((asm.replace("BaseInstance", "InstanceIndex"), "BaseInstance"),
                              (asm.replace("%opaque NonUniform", "%other NonUniform"), "fragmentOpaqueMain"),
                              (asm.replace("%normal NonUniform", "%other NonUniform"), "fragmentMdiMain"),
                              (asm.replace("%cutout %other", "%other %cutout"), "fragmentMdiMain"),
                              (asm.replace("%baseIndex", "%wrong", 1), "fragmentMdiMain"),
                              (asm.replace("%normal NonUniform", "%diffuse NonUniform"), "fragmentMdiMain"),
                              (asm + "OpDecorate %diffuse NonUniform\n", "fragmentMdiMain")):
            with self.assertRaisesRegex(ValueError, entry):
                check_mdi_textures(change, uniform=False, alpha_base=True)

    def test_index_ranges(self):
        base = ("%objects = OpTypeRuntimeArray %GPUCullObject_natural\n"
                "OpDecorate %objects ArrayStride 96\n")
        ranges = (base.replace("Stride 96", "Stride 160") +
                  'OpMemberName %GPUCullObject_natural 10 "rangeBounds"\n'
                  "OpMemberDecorate %GPUCullObject_natural 10 Offset 96\n")
        check_index_ranges(base, enabled=False)
        check_index_ranges(ranges, enabled=True)
        spatial = ranges.replace("rangeBounds", "spatialBounds").replace("Stride 160", "Stride 112")
        check_index_ranges(spatial, enabled=False, spatial=True)
        with self.assertRaisesRegex(ValueError, "stride 112"):
            check_index_ranges(base, enabled=False, spatial=True)
        with self.assertRaisesRegex(ValueError, "host layout"):
            check_index_ranges(spatial.replace("Offset 96", "Offset 100"), enabled=False, spatial=True)
        with self.assertRaisesRegex(ValueError, "one culling layout"):
            check_index_ranges(spatial, enabled=True, spatial=True)
        with self.assertRaisesRegex(ValueError, "stride 160"):
            check_index_ranges(base, enabled=True)
        with self.assertRaisesRegex(ValueError, "host layout"):
            check_index_ranges(ranges.replace("Offset 96", "Offset 100"), enabled=True)
        with self.assertRaisesRegex(ValueError, "stride 96"):
            check_index_ranges(ranges, enabled=False)

    def test_gbuffer_draw_layout(self):
        fallback = ("%arr = OpTypeRuntimeArray %DrawUniformsStorage_natural\n"
                    "OpDecorate %arr ArrayStride 208\n")
        check_gbuffer_draws(fallback, packed=False)
        with self.assertRaisesRegex(ValueError, "stride 192"):
            check_gbuffer_draws(fallback, packed=True)
        packed = fallback.replace("DrawUniformsStorage", "GBufferDraw").replace("208", "192")
        packed += "".join(f"OpMemberDecorate %GBufferDraw_natural {i} Offset {offset}\n"
                          for i, offset in enumerate([0, 64, 80, 84, 88, 92, 96, 100, 104, 108, 112, 124, 128]))
        check_gbuffer_draws(packed, packed=True)
        with self.assertRaisesRegex(ValueError, "offsets"):
            check_gbuffer_draws(packed.replace("Offset 124", "Offset 128"), packed=True)
        with self.assertRaisesRegex(ValueError, "stride 192"):
            check_gbuffer_draws(packed.replace("Stride 192", "Stride 208"), packed=True)

    def test_arithmetic_only(self):
        mixed = "OpCapability Float16\n%v = OpFMul %v3half %a %b"
        check_precision("mixed", mixed, mixed=True)
        check_precision("fallback", "OpCapability Shader", mixed=False)
        with self.assertRaisesRegex(ValueError, "Float16"):
            check_precision("fallback", mixed, mixed=False)
        with self.assertRaisesRegex(ValueError, "missing half"):
            check_precision("mixed", "OpCapability Float16", mixed=True)
        for capability in ("Int16", "StorageInputOutput16", "StoragePushConstant16",
                           "StorageBuffer16BitAccess", "UniformAndStorageBuffer16BitAccess"):
            with self.subTest(capability=capability), self.assertRaisesRegex(ValueError, capability):
                check_precision("mixed", mixed + "\nOpCapability " + capability, mixed=True)


class GBufferTests(unittest.TestCase):
    def test_tile_varying_budget(self):
        def varying(name, kind, flat=False):
            key = "%entryPointParam_vertexMdiMain_" + name
            decoration = f"OpDecorate {key} Flat\n" if flat else ""
            return f"{decoration}{key} = OpVariable %_ptr_Output_{kind} Output\n"

        flat = ("uint", "v4float", "v4float", "uint")
        smooth = ("v2float", "v3float", "v3float", "float", "v3float", "v2float")
        material = "".join(varying(f"flat{i}", kind, True) for i, kind in enumerate(flat))
        surface = "".join(varying(f"smooth{i}", kind) for i, kind in enumerate(smooth))
        check_tile_varyings(material + surface + "%gl_Position = OpVariable %_ptr_Output_v4float Output\n")
        packed = material.replace("_ptr_Output_v4float", "_ptr_Output_v2uint", 1)
        check_tile_varyings(packed + surface, mixed=True)
        compact = surface.replace(varying("smooth5", "v2float"), "")
        check_tile_varyings(material + compact, framebuffer_uv=True)
        check_tile_varyings(packed + compact, mixed=True, framebuffer_uv=True)
        inline = varying("flat0", "uint", True) + varying("flat2", "uint", True)
        for mixed, kind in ((False, "v4float"), (True, "v2uint")):
            attrs = inline + varying("flat1", kind, True) + surface
            check_tile_varyings(attrs, mixed=mixed, inline_factors=True)
            with self.assertRaisesRegex(ValueError, "encoding mismatch"):
                check_tile_varyings(attrs, mixed=mixed)
            with self.assertRaisesRegex(ValueError, "budget"):
                check_tile_varyings(attrs + varying("extra", "float", True), mixed=mixed, inline_factors=True)
        with self.assertRaisesRegex(ValueError, "22/20"):
            check_tile_varyings(packed + surface, mixed=True, framebuffer_uv=True)
        with self.assertRaisesRegex(ValueError, "24/22"):
            check_tile_varyings(material + surface, mixed=True)
        with self.assertRaisesRegex(ValueError, "25/24"):
            check_tile_varyings(material + surface + varying("extra", "float"))
        with self.assertRaisesRegex(ValueError, "11/10 flat"):
            check_tile_varyings(material + varying("extra", "int", True))
        with self.assertRaisesRegex(ValueError, "Missing"):
            check_tile_varyings("")


class CaptureTests(unittest.TestCase):
    def test_small_missing_object_in_letterboxed_view(self):
        from PIL import Image
        from compare_m60 import compare
        with tempfile.TemporaryDirectory() as directory:
            a, b = Path(directory) / "a.png", Path(directory) / "b.png"
            scene = Image.new("L", (256, 160), 60)
            scene.paste(140, (0, 8, 128, 152))
            scene.save(a)
            scene.paste(255, (0, 0, 256, 8))
            scene.save(b)
            self.assertEqual(compare(a, b)["max_block_mae"], 0)
            scene.paste(200, (168, 32, 176, 40))
            scene.save(b)
            result = compare(a, b)
            self.assertGreater(result["ssim_8x8"], .98)
            self.assertEqual(result["max_block_mae"], 140)
            self.assertEqual(result["worst_block_xy"], [168, 32])


class DeviceTests(unittest.TestCase):
    @staticmethod
    def batch(*stamps, period=16666666):
        return ["BATCH", str(period)] + [f"0 {t} 0" for t in stamps]

    def test_deduplicate_and_clip_start(self):
        lines = self.batch(11, 12, 13) + self.batch(14, 13, 15, 0, 2**63-1) + ["DONE"]
        self.assertEqual(parse(lines), (16666666, [13, 14, 15]))

    def test_reject_missing_evidence(self):
        for tail in (self.batch(3, 4) + ["DONE"], self.batch(2, 3, period=8333333) + ["DONE"],
                     self.batch(2, 3), self.batch() + ["DONE"]):
            with self.assertRaises(ValueError):
                parse(self.batch(1, 2) + tail)


class HourTests(unittest.TestCase):
    def test_resolve_metadata_and_diagnostic_captures(self):
        period = 16_666_667
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            times = [i * period for i in range(1, 3602)]
            (root / "present.csv").write_text("actual_present_ns\n" + "\n".join(map(str, times)))
            (root / "timings.log").write_text("\n".join(
                f"present_id={i} actual_ns={t}" for i, t in enumerate(times, 1)))
            (root / "thermal.txt").write_text("")
            (root / "installed.json").write_text("{}")
            for mode in ("sgsr2", "taau"):
                marker = f"resolve={mode} vectors=rg16f visualize=0\n"
                (root / "renderer.log").write_text(marker)
                result = audit(root, 60, period, root / mode)
                self.assertEqual(result["temporal_resolve"], mode)
                self.assertEqual(result["motion_format"], "rg16f")
            (root / "renderer.log").write_text(marker.replace("=0", "=1"))
            with self.assertRaisesRegex(ValueError, "visualization"):
                audit(root, 60, period, root / "debug")
            (root / "renderer.log").write_text(marker + marker.replace("taau", "sgsr2"))
            with self.assertRaisesRegex(ValueError, "Multiple resolve"):
                audit(root, 60, period, root / "mixed")

    def test_hour(self):
        period = 16666667
        frames = list(range(0, 3601 * 10**9, period))
        result = score(frames, period, 3600)
        self.assertTrue(result["cadence_pass"])
        self.assertAlmostEqual(result["one_percent_low"], 60, places=4)
        self.assertFalse(score(frames[:108000] + frames[108010:], period, 3600)["cadence_pass"])
        with self.assertRaises(ValueError):
            score(frames[:-120], period, 3600)


class CameraTests(unittest.TestCase):
    def test_bistro_loop(self):
        for name in ("Bistro.camera", "BistroML.camera"):
            with self.subTest(track=name):
                self.check_track(name)

    def test_ml_opening_frames_the_dancer(self):
        track = list(bake(Path(__file__).with_name("BistroML.camera")))
        center = (-21, 1.15, 8.5)
        for x, y, z, yaw, pitch in track[:8*60]:
            dx, dy, dz = center[0]-x, center[1]-y, center[2]-z
            target_yaw = math.degrees(math.atan2(dz, dx))
            target_pitch = math.degrees(math.atan2(dy, math.hypot(dx, dz)))
            self.assertLess(abs(math.remainder(target_yaw-yaw, 360)), 20)
            self.assertLess(abs(target_pitch-pitch), 10)
            self.assertGreater(math.hypot(dx, dz), 2.5)

    def check_track(self, name):
        track = list(bake(Path(__file__).with_name(name)))
        self.assertEqual(len(track), 7200)
        speeds = []
        for a, b in zip(track, track[1:] + track[:1]):
            speeds.append(math.dist(a[:3], b[:3]) * 60)
            self.assertLess(abs(math.remainder(b[3] - a[3], 360)) * 60, 40)
            self.assertLess(abs(b[4] - a[4]) * 60, 40)
        self.assertGreater(min(speeds), 0)
        self.assertLess(max(speeds) / min(speeds), 1.01)


class CadenceTests(unittest.TestCase):
    def test_120hz_requires_half_rate(self):
        period = 8_333_333
        self.assertTrue(score(list(range(0, 1201 * 10**9, 2 * period)), period)["cadence_pass"])
        self.assertFalse(score(list(range(0, 1201 * 10**9, period)), period)["cadence_pass"])

    def test_missing_or_duplicate_frames(self):
        period = 16_666_667
        series = list(range(0, 1201 * 10**9, period))
        with self.assertRaises(ValueError):
            score(series[:500], period)
        with self.assertRaises(ValueError):
            score([0] + series, period)
        del series[36000:36005]
        self.assertFalse(score(series, period)["cadence_pass"])

    def test_frame_correlation(self):
        log = "present_id=8 actual_ns=1000\npresent_id=9 actual_ns=1101"
        self.assertTrue(correlate([1000, 1100], log, 100)["complete"])
        self.assertFalse(correlate([1000, 1100], log.replace("id=9", "id=10"), 100)["complete"])
        self.assertFalse(correlate([1000, 1200], log, 100)["complete"])

    def test_two_close_presents_match_distinct_frames(self):
        log = ("present_id=8 actual_ns=1000\npresent_id=9 actual_ns=1008\n"
               "serial=8 frame_id=18 cpu_record_ms=1.25\nserial=9 frame_id=19 cpu_record_ms=2.5\n"
               "frame_id=18 gpu_span_ms=11.0\nframe_id=19 gpu_span_ms=12.0\n")
        self.assertTrue(correlate([1000, 1008], log, 100)["complete"])
        self.assertTrue(correlate([999, 1007], log, 100)["complete"])
        self.assertFalse(correlate([1004], log, 100)["complete"])
        self.assertFalse(correlate([1000, 1001], log, 100)["complete"])
        with tempfile.TemporaryDirectory() as folder:
            result = frame_metrics(Path(folder), [1000, 1008], log, 100)
            self.assertEqual(result["gpu_span_ms"]["p99"], 12.0)
            self.assertEqual(result["cpu_record_ms"]["p99"], 2.5)

    def test_metrics_join_by_id_and_do_not_fill_missing_times(self):
        log = ("present_id=5 actual_ns=1000\npresent_id=6 actual_ns=1100\n"
               "serial=5 frame_id=4 cpu_record_ms=1.25\n"
               "frame_id=4 gpu_span_ms=8.35\nframe_id=6 gpu_span_ms=100.0\n")
        with tempfile.TemporaryDirectory() as folder:
            metrics = frame_metrics(Path(folder), [1000, 1101], log, 100)
            self.assertEqual(metrics["cpu_record_ms"]["count"], 1)
            self.assertEqual(metrics["gpu_span_ms"]["p99"], 8.35)

    def test_device_audit_rejects_missing_ids(self):
        period = 16_666_667
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            times = [(i + 1) * period for i in range(3601)]
            (root / "present.csv").write_text("actual_present_ns\n" + "\n".join(map(str, times)))
            lines = [f"present_id={i + 1} actual_ns={t}" for i, t in enumerate(times)]
            (root / "renderer.log").write_text("\n".join(lines))
            counters = [f"serial={i} frame_id={i} cpu_record_ms=1.2" for i in range(1, 601) if i != 400]
            counters += ["phase_frame=18 pass=TileDeferred surface_ms=13 lighting_ms=0 repeats=2",
                         "phase_frame=19 pass=TileDeferred surface_ms=9 lighting_ms=1 repeats=1",
                         "fragment_frame=18 surface=150 lighting=200",
                         "fragment_frame=19 surface=150 lighting=100"]
            counters += ["phase_frame=17 pass=TileDeferred surface_ms=7.25 lighting_ms=2.75",
                         "phase_frame=400 pass=TileDeferred surface_ms=999 lighting_ms=999",
                         "fragment_frame=17 surface=150 lighting=100",
                         "fragment_frame=77 surface=1 lighting=0"]
            counters += ["csm rendered=4 requested=600 end=300", "csm rendered=7 requested=600 end=600",
                         "profile=298 cull total=13 visible=10 frustum=2 occlusion=1 actors=1 actor_visible=1",
                         "profile=299 cull total=13 visible=9 frustum=3 occlusion=1 actors=1 actor_visible=0",
                         "profile=400 cull total=13 visible=9 frustum=3 occlusion=1 actors=0 actor_visible=0",
                         "profile=297 cull total=12 visible=9 frustum=2 occlusion=1 lod=2 saved_indices=90"]
            (root / "timings.log").write_text("\n".join(counters))
            (root / "thermal.txt").write_text("Thermal Status: 0\n  temperature: 257\n")
            (root / "installed.json").write_text("{}")
            result = audit(root, 60, period, root / "report")
            self.assertEqual(result["frames"], len(times))
            self.assertEqual(result["battery_celsius"], [25.7])
            self.assertEqual(result["surface_coverage"], 1.0)
            self.assertEqual(result["tile_boundary_ms"]["Paired total"]["p50"], 10.0)
            self.assertEqual(result["tile_estimate_ms"]["Lighting marginal"]["p50"], 3.0)
            self.assertEqual(result["fragment_invocations"]["ratio"]["p50"], 1.5)
            self.assertEqual(result["csm_samples"], {"rendered": 4, "requested": 600})
            self.assertEqual(result["actor_samples"], {"count": 2, "present": 2, "visible": 1})
            self.assertIn("297,12,9,2,1,2,90", (root / "report/culling.csv").read_text())
            del lines[10]
            (root / "renderer.log").write_text("\n".join(lines))
            with self.assertRaisesRegex(ValueError, "gap"):
                audit(root, 60, period, root / "incomplete")

    def test_short_run_never_qualifies(self):
        period = 16_666_667
        self.assertFalse(score(list(range(0, 61 * 10**9, period)), period, 60)["cadence_pass"])


if __name__ == "__main__":
    unittest.main()
