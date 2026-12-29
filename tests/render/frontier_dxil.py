"""Compile the shared Frontier shader entries for D3D12. This cannot validate a D3D12 device."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

ENTRY = [
    ("shader.frontier_hybrid", "frontierHybridMain", "compute"),
    ("shader.frontier_vb", "frontierResolve", "fragment"),
    ("shader.frontier_vb", "frontierVisibility", "compute"),
    ("shader.frontier_traversal", "frontierTraverse", "compute"),
    ("shader.light", "fragmentVelocityMain", "fragment"),
    ("shader.light", "fragmentTAAResolveMain", "fragment"),
    ("shader.gbuffer", "vertexMdiMain", "vertex"),
    ("shader.gbuffer", "fragmentMain", "fragment"),
    ("shader.gbuffer", "fragmentMdiMain", "fragment"),
    ("shader.shadow", "fragmentMdiMain", "fragment"),
    ("shader.depth_prepass", "fragmentMdiMain", "fragment"),
    ("shader.forward", "fragmentMdiMain", "fragment"),
    ("shader.gpu_culling", "gpuCullingMain", "compute"),
    ("intro/intro_reference_pt", "CS_ReferencePathTrace", "compute"),
]


def trace_layout(dx, spv, entry_name):
    """Check HybridPrograms and the independent reference tracer on both targets."""
    srvs = dict(enumerate(("introScene introInstances introEnvironment introPointLights "
                           "introVertexArena introIndexArena introMaterials introSpotLights").split()))
    srvs.update({9:"introEmissiveLights", 16:"introBindlessTextures"})
    fields = ("cameraPosition cameraForward cameraRight sunDirection sunColor params0 params1 "
              "extentAndInv params2").split()
    if entry_name == "frontierHybridMain":
        srvs[8] = "previousInstances"
        srvs.update(enumerate("zBuffer baseRough normalMetal emissionBuffer motionBuffer surfaces".split(), 10))
        uavs = ("hdr diffuseInput specularInput normalGuide viewZ motionGuide filteredDiffuse filteredSpecular "
                "directDiff directSpec diffuseGI specularGI history candidates tiles arguments metrics pageFeedback")
        samplers = "introLinear"
        fields.append("inverseViewProjection")
        size = 224
    elif entry_name == "CS_ReferencePathTrace":
        # Register t8 is unused. The cutout sampler differs from the radiance sampler.
        uavs = "introAccum pageFeedback"
        samplers = "introLinear introCoverage"
        size = 160
    else:
        raise ValueError("unknown ray entry " + entry_name)
    names = (srvs, dict(enumerate(uavs.split())), dict(enumerate(samplers.split())))
    layout = dict(zip(fields, range(0, 16*len(fields), 16)), params3=size-16)
    kinds = ["shaderResource", "unorderedAccess", "samplerState"]
    expected = {"introConst": (("pushConstantBuffer", 0, 0), ("constantBuffer", 0, 0, 1))}
    for space, group in enumerate(names):
        for slot, name in group.items():
            expected[name] = (("descriptorTableSlot", space, slot),
                              (kinds[space], 0, slot, 512 if name == "introBindlessTextures" else 1))
    for target, data in (("DXIL", dx), ("SPIR-V", spv)):
        entry, = data["entryPoints"]
        if entry["name"] != entry_name or entry["threadGroupSize"] != [8, 8, 1]:
            raise ValueError(target + " entry")
        bindings = {r["name"]: r["binding"] for r in entry["bindings"] if r["binding"].get("used", 1)}
        if len(bindings) != sum(1 for b in entry["bindings"] if b["binding"].get("used", 1)):
            raise ValueError(target + " duplicate binding")
        if set(bindings) != set(expected):
            raise ValueError(target + " binding set " + str(set(bindings)^set(expected)))
        for name, b in bindings.items():
            key = b["kind"], b.get("space", 0), b["index"]
            if target == "DXIL":
                key += (b.get("count", 1),)
            if key != expected[name][int(target == "DXIL")]:
                raise ValueError(f"{target} {name} has wrong binding {key}")
        block = next(row["type"] for row in data["parameters"] if row["name"] == "introConst")
        offsets = {f["name"]: f["binding"]["offset"] for f in block["elementType"]["fields"]}
        if block["elementVarLayout"]["binding"]["size"] != size or offsets != layout:
            raise ValueError(f"{target} incompatible {entry_name} constants")
    return dict(bindings=expected, offsets=layout, size=size)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("slangc")
    parser.add_argument("nrd", type=Path, help="directory containing NRD.hlsli")
    parser.add_argument("--config", type=Path, help="directory with the generated NRDConfig.hlsli")
    parser.add_argument("output", type=Path)
    parser.add_argument("--runtime", action="store_true",
                        help="Match D3D12Pipelines optimization/debug flags and check the Hybrid and reference PT reflection ABI")
    args = parser.parse_args()
    args.output.mkdir(exist_ok=True, parents=True)
    (args.nrd / "NRD.hlsli").resolve(strict=True)
    results = {}
    errors = []
    for shader, entry, stage in ENTRY:
        alpha=shader in ("shader.shadow","shader.depth_prepass","shader.forward")
        key=shader+"."+entry if alpha else entry
        target = args.output / (key+".dxil")
        target.unlink(missing_ok=True)
        common = [args.slangc, "shaders/"+shader+".slang", "-entry", entry, "-stage", stage,
                  "-lang", "slang", "-matrix-layout-column-major", "-I.", "-I"+str(args.config or args.nrd),
                  "-I"+str(args.nrd), "-DDEMO_D3D12=1"]
        if alpha:common.append("-DDEMO_SPECIALIZATION_0=1")
        if entry == "frontierHybridMain":
            common += ["-O2", "-fp-mode", "precise"]
        elif args.runtime:
            common.append("-O2" if shader == "shader.frontier_vb" else "-O0")
        if args.runtime:
            common.append("-g1")
        cmd = common + ["-target", "dxil", "-profile", "sm_6_6", "-o", str(target)]
        dx = args.output / (key+".dx.json")
        if args.runtime:
            dx.unlink(missing_ok=True)
            cmd += ["-reflection-json", str(dx)]
        log = args.output / (key+".log")
        with log.open("wb") as f:
            r = subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, timeout=180)
        data = target.read_bytes() if target.is_file() else b""
        results[key] = dict(command=cmd, status=r.returncode, bytes=len(data),
                              sha256=hashlib.sha256(data).hexdigest())
        if r.returncode or data[:4] != b"DXBC" or b"DXIL" not in data:
            errors.append(str(log))
            continue
        if not args.runtime:
            continue
        spv = args.output / (key+".spv.json")
        binary = args.output / (key+".spv")
        spv.unlink(missing_ok=True)
        binary.unlink(missing_ok=True)
        reflect = common + ["-target", "spirv", "-profile", "spirv_1_6", "-emit-spirv-directly",
                            "-force-glsl-scalar-layout", "-fvk-use-entrypoint-name",
                            "-reflection-json", str(spv), "-o", str(binary)]
        results[key]["spirv_command"] = reflect
        with log.open("ab") as f:
            status = subprocess.run(reflect, stdout=f, stderr=subprocess.STDOUT, timeout=180).returncode
        if status or not binary.exists() or not spv.exists() or not dx.exists():
            errors.append(str(log))
            continue
        reflection = [json.loads(path.read_text()) for path in (dx, spv)]
        if entry in ("frontierHybridMain", "CS_ReferencePathTrace"):
            results[key]["abi"] = trace_layout(*reflection, entry)
    (args.output / "dxil.json").write_text(json.dumps(results, indent=2)+"\n")
    if errors:
        raise SystemExit("Failed DXIL compilation, see " + ", ".join(errors))
    print(len(ENTRY), "DXIL entries compiled", "with runtime reflection checks" if args.runtime else "")


if __name__ == "__main__":
    main()
