"""Check the actual embedded Android Slang payloads and M60 attachment ABI."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess


MIXED_MODULES = {
    "shader.gbuffer", "shader.light", "shader.light_gpu_driven",
    "gtao", "grass_raster",
}


def check_precision(variant, asm, *, mixed):
    """An arithmetic-only variant must not widen the device requirements for storage or stage IO."""
    capabilities = set(re.findall(r"OpCapability (\w+)", asm))
    if ("Float16" in capabilities) != mixed:
        raise ValueError(f"{variant}: unexpected Float16 requirement")
    if mixed and not re.search(r"OpF(?:Mul|Add|Sub) %(?:v[234])?half\b", asm):
        raise ValueError(f"{variant}: missing half arithmetic")
    forbidden = capabilities & {"Int16", "StorageInputOutput16", "StoragePushConstant16",
                                "StorageBuffer16BitAccess", "UniformAndStorageBuffer16BitAccess"}
    if forbidden:
        raise ValueError(f"{variant}: unexpected storage or integer capability {sorted(forbidden)}")


def check_panel_rotation(asm, *, enabled):
    """Only the rotated direct path passes a quarter-turn count via firstInstance."""
    entry = re.search(r'OpEntryPoint Vertex %\S+ "vertexPanelMain"([^\n]*)', asm)
    if bool(entry) != enabled:
        raise ValueError("Unexpected panel vertex entry point configuration")
    if entry:
        base = set(re.findall(r"OpDecorate (%\S+) BuiltIn BaseInstance\b", asm))
        if not base.intersection(entry[1].split()):
            raise ValueError("Panel vertex shader must receive the base instance")


def check_fullscreen_write(asm, name):
    """For the inlined Slang entry, reject any return reachable without an RGBA store."""
    entry = re.search(rf'OpEntryPoint Fragment (%\S+) "{re.escape(name)}"([^\n]*)', asm)
    body = entry and re.search(rf"^\s*{re.escape(entry[1])}\s*=\s*OpFunction\b(.*?)OpFunctionEnd",
                               asm, re.M | re.S)
    if not body:
        raise ValueError(f"{name}: missing fullscreen entry")
    interface = set(entry[2].split())
    colors = interface.intersection(re.findall(r"OpDecorate (%\S+) Location 0\b", asm))
    colors.intersection_update(re.findall(r"(%\S+)\s*=\s*OpVariable %_ptr_Output_v4float Output\b", asm))
    masks = set(re.findall(r"OpDecorate (%\S+) BuiltIn SampleMask\b", asm))
    if len(colors) != 1 or interface & masks:
        raise ValueError(f"{name}: expected location 0 RGBA output without sample masking")
    # Check the entire entry, including instructions after a store. Calls would
    # require interprocedural analysis, so reject a change to non-inlined code.
    if re.search(r"\bOp(?:Kill|TerminateInvocation|DemoteToHelperInvocation(?:EXT)?|FunctionCall)\b", body[1]):
        raise ValueError(f"{name}: cannot guarantee fragment coverage")
    parts = re.split(r"(%\S+)\s*=\s*OpLabel\b", body[1])
    blocks = dict(zip(parts[1::2], parts[2::2]))
    if not blocks or "OpReturn" not in body[1]:
        raise ValueError(f"{name}: missing fullscreen control flow")
    store = re.compile(rf"\bOpStore\s+{re.escape(colors.pop())}\s+%")
    pending = [parts[1]]
    seen = set()
    while pending:
        label = pending.pop()
        if label in seen:
            continue
        seen.add(label)
        block = blocks.get(label, "").strip()
        if store.search(block):
            continue
        tail = block.splitlines()[-1].split() if block else []
        if tail and tail[0] == "OpBranch":
            pending.append(tail[1])
        elif tail and tail[0] == "OpBranchConditional":
            pending.extend(tail[2:4])
        elif tail and tail[0] == "OpSwitch":
            pending.extend(tail[2::2])
        else:
            raise ValueError(f"{name}: path without a full color write at {label}")


def check_tile_lighting(asm, *, early, compare):
    """Check both attachment order and the shadow sampler instruction family."""
    entry = re.search(r'OpEntryPoint Fragment (%\S+) "fragmentHdrMain"', asm)
    if not entry:
        raise ValueError("Missing tile lighting entry")
    body = re.search(rf"^\s*{re.escape(entry[1])}\s*=\s*OpFunction\b(.*?)OpFunctionEnd",
                     asm, re.MULTILINE | re.DOTALL)
    if not body or asm.count("OpImageRead ") != 4:
        raise ValueError("Expected four current-pixel loads")
    before, branch, _ = body[1].partition("OpBranchConditional ")
    if not branch or before.count("OpImageRead ") != (4 if early else 1):
        raise ValueError("Unexpected tile input order before background branch")
    manual = asm.count("OpImageGather ")
    hardware = asm.count("OpImageDrefGather ")
    expected, unexpected = (hardware, manual) if compare else (manual, hardware)
    if unexpected or not expected or expected % 4:
        raise ValueError("Expected four matching gathers per CSM filter")


def check_tile_varyings(asm, *, mixed=False, framebuffer_uv=False, inline_factors=False):
    """Budget the MDI user outputs in 32-bit components, excluding SV_Position."""
    outputs = re.findall(r"(%entryPointParam_vertexMdiMain_\w+)\s*=\s*OpVariable %(\w+) Output\b", asm)
    flat = set(re.findall(r"OpDecorate (%\w+) Flat\b", asm))
    if not outputs:
        raise ValueError("Missing tile MDI vertex outputs")
    total = material = 0
    for name, pointer in outputs:
        width = re.fullmatch(r"_ptr_Output_(?:v([234]))?(?:float|uint|int)", pointer)
        if not width:
            raise ValueError(f"Unaccounted tile MDI varying type: {pointer}")
        components = int(width[1] or 1)
        total += components
        if name in flat:
            material += components
    flat_budget = (8 if mixed else 10) - (4 if inline_factors else 0)
    # UV, normal, tangent, handedness, previous clip XYW, optional current clip XY.
    total_budget = (12 if framebuffer_uv else 14) + flat_budget
    if total > total_budget or material > flat_budget:
        raise ValueError(f"Tile MDI varying budget exceeded: {total}/{total_budget} components, "
                         f"{material}/{flat_budget} flat")
    if material != flat_budget:
        raise ValueError(f"Tile MDI material encoding mismatch: {material} flat, expected {flat_budget}")


def check_gbuffer_draws(asm, *, packed):
    """Match the storage array to the selected host upload path in both shader variants."""
    record = "GBufferDraw" if packed else "DrawUniformsStorage"
    stride = 192 if packed else 208
    array = re.search(rf"(%\w+)\s*=\s*OpTypeRuntimeArray (%{record}\w*)\b", asm)
    if not array or not re.search(rf"OpDecorate {array[1]} ArrayStride {stride}\b", asm):
        raise ValueError(f"Expected {record} with stride {stride} in GBuffer MDI")
    if packed:
        offsets = {int(i): int(x) for i, x in re.findall(
            rf"OpMemberDecorate {array[2]} (\d+) Offset (\d+)", asm)}
        expected = (0, 64, 80, 84, 88, 92, 96, 100, 104, 108, 112, 124, 128)
        if offsets != dict(enumerate(expected)):
            raise ValueError("GBufferDraw offsets do not match the packed upload")


def check_alpha_base(asm, body, nonuniform):
    """Only the true arm of the alpha specialization may skip NonUniform."""
    spec = re.search(r"OpDecorate (%\w+) SpecId 0\b", asm)
    branch = spec and re.search(rf"OpBranchConditional {spec[1]}\s+(%\w+)\s+(%\w+)", body)
    access = r"(%\w+)\s*=\s*OpAccessChain %\w+ %inTexture\s+(%\w+)"

    def lookup(label):
        block = re.search(rf"{label}\s*=\s*OpLabel\b(.*?)\bOpBranch\b", body, re.S)
        reads = re.findall(access, block[1]) if block else []
        return reads[0] if len(reads) == 1 else None

    if branch:
        cutout, fallback = lookup(branch[1]), lookup(branch[2])
        dynamic = [p for p, _ in re.findall(access, body) if p not in nonuniform]
        if cutout and fallback and cutout[1] == fallback[1] and dynamic == [cutout[0]]:
            return
    raise ValueError("Unexpected cutout texture indexing in fragmentMdiMain")


def check_mdi_textures(asm, *, uniform, alpha_base=False):
    """Check the actual array pointers, not just module-wide NonUniform capability."""
    nonuniform = set(re.findall(r"OpDecorate (%\w+) NonUniform(?:EXT)?\b", asm))

    def entry(name):
        body = re.search(rf"%{name}\s*=\s*OpFunction\b(.*?)OpFunctionEnd", asm, re.S)
        if not body:
            raise ValueError(f"Missing GBuffer entry {name}")
        return body[1]

    if uniform or alpha_base:
        base = re.search(r"OpDecorate (%\w+) BuiltIn BaseInstance\b", asm)
        if not base or not re.search(rf"OpLoad %\w+ {base[1]}\b", entry("vertexMdiMain")):
            raise ValueError("Draw-uniform MDI textures require BaseInstance")
    for name in ("fragmentMain", "fragmentMdiMain", "fragmentOpaqueMain"):
        body = entry(name)
        if alpha_base and not uniform and name == "fragmentMdiMain":
            check_alpha_base(asm, body, nonuniform)
            continue
        pointers = re.findall(r"(%\w+)\s*=\s*OpAccessChain %\w+ %inTexture\b", body)
        expected_nonuniform = not uniform or name == "fragmentMain"
        if not pointers or any((p in nonuniform) != expected_nonuniform for p in pointers):
            raise ValueError(f"Unexpected texture indexing in {name}")


def check_fixed_world(asm, *, enabled):
    """ID 22 is opt-in and must leave the ordinary vertex path available."""
    ids = re.findall(r"OpDecorate (%\w+) SpecId 22\b", asm)
    if not enabled:
        if ids or "%fixedWorld" in asm:
            raise ValueError("Unexpected fixed-world GBuffer specialization")
        return
    if ids != ["%fixedWorld"] or not re.search(r"%fixedWorld\s*=\s*OpSpecConstant %uint 0\b", asm):
        raise ValueError("Expected fixed-world constant 22 with default zero")
    functions = re.findall(r"(%\w+)\s*=\s*OpFunction\s+(.*?)OpFunctionEnd", asm, re.S)
    if [f for f, body in functions if re.search(r"%fixedWorld\b", body)] != ["%vertexMdiMain"]:
        raise ValueError("Fixed-world specialization must only affect the MDI vertex shader")


def check_opaque_instances(asm, *, enabled):
    """The packed firstInstance contains a table offset, never a logical instance number."""
    if not enabled:
        if "%instanceMap" in asm:
            raise ValueError("Unexpected instance mapping in the standard GBuffer")
        return
    users = re.findall(r'OpEntryPoint (\w+) %\w+ "(\w+)"[^\n]* %instanceMap\b', asm)
    if users != [("Vertex", "vertexMdiMain")] or not all(re.search(pattern, asm) for pattern in (
            r"OpDecorate %instanceMap DescriptorSet 2\b", r"OpDecorate %instanceMap Binding 2\b",
            r"OpDecorate %groupedOpaque SpecId 21\b")):
        raise ValueError("Opaque instance mapping does not match the vertex pipeline layout")
    first = re.search(r"(%\w+)\s*=\s*OpLoad %int %gl_BaseInstance\b", asm)
    instance = re.search(r"(%\w+)\s*=\s*OpLoad %int %gl_InstanceIndex\b", asm)
    if not first or not instance or not re.search(rf"OpISub %int {instance[1]} {first[1]}\b", asm):
        raise ValueError("Expected logical instance relative to BaseInstance")


def check_material_order(asm, *, enabled):
    """The distance sort borrows three high object bits only on the guarded path."""
    if not enabled:
        if "%materialOffsets" in asm:
            raise ValueError("Unexpected material order histogram")
        return
    users = re.findall(r'OpEntryPoint (\w+) %\w+ "(\w+)" [^\n]*%materialOffsets\b', asm)
    if users != [("GLCompute", "orderOpaqueMain")] or not re.search(
            r"%materialOffsets\s*=\s*OpVariable %\w+ Workgroup\b", asm):
        raise ValueError("Missing workgroup histogram in the opaque ordering pass")
    body = re.search(r"%orderOpaqueMain\s*=\s*OpFunction\b(.*?)OpFunctionEnd", asm, re.S)
    required = (r"OpUGreaterThanEqual %bool %\w+ %uint_256\b",
                r"OpULessThanEqual %bool %\w+ %uint_8192\b",
                r"OpShiftLeftLogical %uint %\w+ %uint_29\b",
                r"OpShiftRightLogical %uint %\w+ %uint_29\b",
                r"OpBitwiseAnd %uint %\w+ %uint_8191\b")
    if not body or not all(re.search(pattern, body[1]) for pattern in required):
        raise ValueError("Expected guarded 13-bit object index and 3-bit material tag")


def check_index_ranges(asm, *, enabled, spatial=False):
    """Keep the culling record in sync with GPUSceneRegistry, including the no-range build."""
    array = re.search(r"(%\w+)\s*=\s*OpTypeRuntimeArray (%GPUCullObject\w*)\b", asm)
    if enabled and spatial:
        raise ValueError("Choose one culling layout")
    stride = 160 if enabled else (112 if spatial else 96)
    if not array or not re.search(rf"OpDecorate {array[1]} ArrayStride {stride}\b", asm):
        raise ValueError(f"Expected GPUCullObject with stride {stride}")
    for name, expected in (("rangeBounds", enabled), ("spatialBounds", spatial)):
        member = re.search(rf'OpMemberName {array[2]} (\d+) "{name}"', asm)
        if bool(member) != expected or (member and not re.search(
                rf"OpMemberDecorate {array[2]} {member[1]} Offset 96\b", asm)):
            raise ValueError(f"{name} does not match the host layout")


def check(build, sdk, tile, hiz=False):
    root = build / "_autogen"
    tools = sdk if (sdk / "spirv-dis.exe").is_file() else sdk / "Bin"
    cache = (build / "CMakeCache.txt").read_text()
    framebuffer_uv = bool(re.search(r"(?mi)^MGIP_FRAMEBUFFER_UV:\w+=(?:on|true|1)$", cache))
    inline_factors = bool(re.search(r"(?mi)^MGIP_INLINE_GBUFFER_FACTORS:\w+=(?:on|true|1|yes|y)$", cache))
    packed_draws = inline_factors or bool(re.search(r"(?mi)^MGIP_PACK_GBUFFER_DRAWS:\w+=(?:on|true|1|yes|y)$", cache))
    uniform = bool(re.search(r"(?mi)^MGIP_DRAW_UNIFORM_TEXTURES:\w+=(?:on|true|1|yes|y)$", cache))
    alpha_base = bool(re.search(r"(?mi)^MGIP_ALPHA_UNIFORM_BASE:\w+=(?:on|true|1|yes|y)$", cache))
    early_tile_inputs = bool(re.search(r"(?mi)^MGIP_EARLY_TILE_INPUTS:\w+=(?:on|true|1|yes|y)$", cache))
    skip_clears = bool(re.search(r"(?mi)^MGIP_SKIP_FULLSCREEN_CLEARS:\w+=(?:on|true|1|yes|y)$", cache))
    shadow_compare = bool(re.search(r"(?mi)^MGIP_SHADOW_GATHER_COMPARE:\w+=(?:on|true|1|yes|y)$", cache))
    ranges = bool(re.search(r"(?mi)^MGIP_CULL_INDEX_RANGES:\w+=(?:on|true|1|yes|y)$", cache))
    spatial = bool(re.search(r"(?mi)^MGIP_SPATIAL_BOUNDS:\w+=(?:on|true|1|yes|y)$", cache))
    instancing = bool(re.search(r"(?mi)^MGIP_OPAQUE_INSTANCING:\w+=(?:on|true|1|yes|y)$", cache))
    fixed_world = bool(re.search(r"(?mi)^MGIP_FIXED_WORLD_MDI:\w+=(?:on|true|1|yes|y)$", cache))
    material_order = bool(re.search(r"(?mi)^MGIP_OPAQUE_MATERIAL_ORDER:\w+=(?:on|true|1|yes|y)$", cache))
    dance = re.search(r"(?mi)^MGIP_GPU_SKINNING:\w+=(?:on|true|1)$", cache) is not None
    static_depth = hiz and re.search(r"(?mi)^MGIP_RASTER_LOD:\w+=(?:on|true|1)$", cache) is not None
    result = {}
    modules = ["shader.gbuffer", "shader.light_gpu_driven", "shader.gpu_culling",
               "clustered_light_cull", "shader.shadow", "shader.shadow_culling", "shader.forward"]
    if tile:
        modules.extend(("shader.light", "gtao", "ao_denoise", "shader.ibl_dfg",
                        "shader.ibl_irradiance", "shader.ibl_prefilter"))
    if hiz:
        modules.extend(("shader.depth_prepass", "shader.depth_pyramid"))
    if tile and re.search(r"(?mi)^MGIP_RASTER_LOD:\w+=(?:on|true|1)$", cache):
        modules.append("grass_raster")
    variants = [m + ".slang" for m in modules]
    if tile:
        variants.extend(m + ".slang.fp16" for m in modules if m in MIXED_MODULES)
    panel = all(re.search(rf"(?mi)^MGIP_{mode}_PRESENT:\w+=(?:on|true|1|yes|y)$", cache)
                for mode in ("DIRECT", "ROTATED"))
    entry_points = {}
    for variant in variants:
        mixed = variant.endswith(".fp16")
        module = variant.removesuffix(".fp16").removesuffix(".slang")
        path = root / (variant + ".spv")
        header = path.with_suffix(".h").read_text(encoding="utf-8")
        payload = b"".join(struct.pack("<I", int(x, 16)) for x in re.findall(r"0x[0-9a-fA-F]{8}", header))
        if payload != path.read_bytes():
            raise ValueError(f"{module}: embedded bytecode differs from validated output")
        subprocess.run([tools / "spirv-val.exe", "--target-env", "vulkan1.1spv1.4",
                        "--scalar-block-layout", path], check=True)
        asm = subprocess.check_output([tools / "spirv-dis.exe", path], encoding="utf-8")
        if re.search(r"OpCapability (Int64|UniformAndStorageBuffer16BitAccess)\b|OpConvertUToPtr", asm):
            raise ValueError(f"{module}: unsupported mobile capability")
        if tile and module in MIXED_MODULES:
            check_precision(variant, asm, mixed=mixed)
            entries = set(re.findall(r'OpEntryPoint (\w+) %\S+ "([^"]+)"', asm))
            if not entries or entries != entry_points.setdefault(module, entries):
                raise ValueError(f"{variant}: mixed and fallback entry points differ")
        if module == "shader.light_gpu_driven":
            check_panel_rotation(asm, enabled=panel)
            if skip_clears:
                for entry in ("fragmentTAAResolveMain", "fragmentBloomPrefilterMain",
                              "fragmentBloomDownsampleMain", "fragmentBloomUpsampleMain"):
                    check_fullscreen_write(asm, entry)
        if module == "grass_raster":
            required = ("grassClear", "grassBlades", "grassScreen", "grassSurface")
            if any(f'"{name}"' not in asm for name in required) or "OpAtomicUMax" not in asm:
                raise ValueError("Missing grass raster stage or visibility atomic")
            if "DepthReplacing" not in asm or "OpDecorate %entryPointParam_grassSurface_velocity Location 3" not in asm:
                raise ValueError("Grass must write scene depth and motion")
            for i, offset in enumerate((0, 64, 128, 192, 256, 272, 288, 304, 320, 336)):
                if not re.search(rf"OpMemberDecorate %GrassCamera\w* {i} Offset {offset}\b", asm):
                    raise ValueError(f"Invalid grass camera ABI at {offset}")
        if tile and module == "shader.light":
            if asm.count("OpEntryPoint ") != 1 or '"fragmentHdrMain"' not in asm:
                raise ValueError("Local lighting must have exactly one fragment entry")
            for slot, name in enumerate(("tileBase", "tileMaterial", "tileEmissive", "tileDepth")):
                for key, value in [("DescriptorSet", 2), ("Binding", slot), ("InputAttachmentIndex", slot)]:
                    if not re.search(rf"OpDecorate %{name} {key} {value}\b", asm):
                        raise ValueError(f"{name}: expected {key} {value}")
            for slot, name in ((9, "iblIrradianceMap"), (10, "iblPrefilteredMap")):
                if f"OpDecorate %{name} Binding {slot}" not in asm:
                    raise ValueError(f"Missing split-sum resource {name}")
            for field in ("reflectionProbeCenter", "reflectionProbeExtent", "footCenters"):
                if f'"{field}"' not in asm:
                    raise ValueError(f"Missing tile lighting field {field}")
            check_tile_lighting(asm, early=early_tile_inputs, compare=shadow_compare)
            if skip_clears:
                check_fullscreen_write(asm, "fragmentHdrMain")
        elif "OpCapability InputAttachment" in asm:
            raise ValueError(f"{module}: local input leaked into standalone module")
        if module == "shader.gbuffer":
            if tile:
                check_gbuffer_draws(asm, packed=packed_draws)
                check_opaque_instances(asm, enabled=instancing)
                check_fixed_world(asm, enabled=fixed_world)
                check_mdi_textures(asm, uniform=uniform, alpha_base=alpha_base)
                check_tile_varyings(asm, mixed=mixed, framebuffer_uv=framebuffer_uv,
                                    inline_factors=inline_factors)
                mapping = re.search(r'OpMemberName (%\w+) (\d+) "framebufferToUnjitteredUv"', asm)
                if bool(mapping) != framebuffer_uv or (mapping and
                        f"OpMemberDecorate {mapping[1]} {mapping[2]} Offset 800" not in asm):
                    raise ValueError("Tile motion-vector mapping does not match CameraUniforms")
                early = re.findall(r"OpExecutionMode %(\w+) EarlyFragmentTests", asm)
                if early != ["fragmentOpaqueMain"]:
                    raise ValueError(f"Expected early depth only on opaque geometry: {early}")
            locations = re.findall(r"OpDecorate %entryPointParam_fragmentMdiMain_gbuffer\d Location (\d+)", asm)
            if sorted(locations) != ["0", "1", "2"]:
                raise ValueError(f"Unexpected GBuffer outputs: {locations}")
            if tile and not re.search(r"OpDecorate %entryPointParam_fragmentMdiMain_velocity Location 3\b", asm):
                raise ValueError("Tile path must export RG motion in target 3")
            if tile and dance and not re.search(r"OpMemberDecorate %\w*SkinningUniforms\w* 1 Offset 4160", asm):
                raise ValueError("Missing previous frame palette at byte 4160")
        if module == "shader.gpu_culling" and ("depthPyramidTexture" in asm) != hiz:
            raise ValueError("Depth pyramid binding does not match the visibility profile")
        if module == "shader.gpu_culling" and tile and static_depth:
            check_index_ranges(asm, enabled=ranges, spatial=spatial)
            check_material_order(asm, enabled=material_order)
            slots = re.findall(r"OpAccessChain %\w+ %depthPyramidTexture %(\w+)", asm)
            if not slots or not set(slots) <= {"int_0", "uint_0"}:
                raise ValueError("Mobile Hi-Z reads must use a single mip-chain descriptor")
            if "OpImageQueryLevels" not in asm or not re.search(r"OpImageFetch .* Lod %", asm):
                raise ValueError("Expected explicit Hi-Z LOD reads bounded by the sampled chain")
        if static_depth and module == "shader.depth_prepass":
            if "OpDecorate %skinning " in asm or '"skinPalette"' in asm:
                raise ValueError("Static occluder prepass must not read the actor palette")
        elif dance and module in {"shader.gbuffer", "shader.shadow", "shader.depth_prepass", "shader.gpu_culling"}:
            if module != "shader.gpu_culling" and not all(
                    f"OpDecorate %skinning {key}" in asm for key in ("DescriptorSet 1", "Binding 5")):
                raise ValueError(f"{module}: missing independent skinning binding")
            if module != "shader.gpu_culling" and not re.search(
                    r"%skinning = OpVariable %\w+ StorageBuffer\b", asm):
                raise ValueError(f"{module}: the skinning palette must use a storage buffer")
            fields = {"dynamicBounds": 368} if module == "shader.gpu_culling" else {"skinPalette": 0}
            for field, offset in fields.items():
                name = re.search(rf'OpMemberName (%\w+) (\d+) "{field}"', asm)
                if not name or f"OpMemberDecorate {name[1]} {name[2]} Offset {offset}" not in asm:
                    raise ValueError(f"{module}: invalid {field} ABI")
        result[module + (".fp16" if mixed else "")] = hashlib.sha256(payload).hexdigest()
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("build", type=Path)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("profile", choices=("frustum", "tile", "tilehiz", "tilehizlod", "tilelod"))
    args = parser.parse_args()
    print(json.dumps(check(args.build, args.sdk, args.profile.startswith("tile"), args.profile.startswith("tilehiz")), indent=2))
