"""Prepare matched source trees and fixtures, or collect the two Windows runs.

Pack from the repository root. After extraction use 'python collect.py check'
and 'python collect.py capture OUTPUT --nrd PATH' on the Windows host.
"""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import platform
import re
import subprocess
import sys
import tempfile
from urllib.parse import unquote, urlsplit
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

VIEWS=("camera0","camera3","wallcamera2","frontier-masked")
ENV="lilienstein_4k.ktx2"
TREES=("baseline","candidate")
COMMON_TESTS=("runtime_gltf_source","runtime_scene_update","renderer_selection","pass_execution",
              "frame_history","rt_framework_contract","frontier_nrd")
BASE="ce074a14bf5901139feb7e2a01dd39a719e07860"


def require(value,message):
    if not value:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def checked(name):
    p=PurePosixPath(name)
    require(not p.is_absolute() and ".." not in p.parts and "\\" not in name and ":" not in name and
            str(p)==name and name not in (".",""),"invalid portable name "+name)
    return name


def git(*args):
    return subprocess.check_output(["git",*args])


def source(sha1):
    with ZipFile(io.BytesIO(git("archive","--format=zip",sha1))) as archive:
        return {checked(p):archive.read(p) for p in archive.namelist() if not p.endswith("/")}


def current():
    tracked=git("ls-files","-z").decode().split("\0")
    new=git("ls-files","--others","--exclude-standard","-z","--","src","shaders","cmake",
            "tools/viewer","tests/render","docs/frontier-*.md").decode().split("\0")
    files={}
    for p in tracked+new:
        if not p or not Path(p).is_file():
            continue
        if p in new:
            require(Path(p).suffix in (".cpp",".h",".hpp",".slang",".metal",".py",".cmake",".inl",".md"),
                    "inspect untracked file before packing "+p)
        require(not Path(p).is_symlink(),"unexpected symlink "+p)
        files[checked(p)]=Path(p).read_bytes()
    return files


SPONZA_ID = "ac994bccb10f6df36b27436af9462be106248383412845d83dfe2961198bbd4c"


def local_assets(doc, directory):
    for entry in doc.get("buffers", []) + doc.get("images", []):
        uri = entry.get("uri", "")
        if not uri or uri.startswith("data:"):
            continue
        require(not urlsplit(uri).scheme and not urlsplit(uri).netloc, "expected local asset")
        name = checked(unquote(uri))
        yield name, (directory/name).read_bytes()


def prepare_sponza(source, output):
    """Reconstruct A01's five JSON files from the original unlit glTF and its own assets."""
    require(not output.exists(), "use a new fixture directory")
    doc = json.loads(source.read_bytes())
    require(len(doc["nodes"]) == 381 and len(doc["materials"]) == 25 and not doc.get("cameras")
            and "KHR_lights_punctual" not in doc.get("extensionsUsed", []), "expected the original Sponza export")
    files = dict(local_assets(doc, source.parent))
    doc["cameras"] = [dict(type="perspective", perspective=dict(
        yfov=1.05, znear=.05, zfar=100, aspectRatio=16/9))]
    camera = dict(name="Atrium", camera=0, translation=[9, 1.7, 0], rotation=[0, .70710678, 0, .70710678])
    sun = dict(name="Sun", rotation=[-.6593846719714731, 0, 0, .751805729140895])
    lights = [dict(type="directional", color=[1, .95, .9], intensity=2800)]
    nodes = [sun]
    for x in (-9, -3, 3, 9):
        nodes.append(dict(name="Fill"+str(x), translation=[x, 3.5, 0]))
        lights.append(dict(type="point", color=[.92, .95, 1], intensity=6, range=12))
    extension = "KHR_lights_punctual"
    for i, node in enumerate(nodes):
        node["extensions"] = {extension: dict(light=i)}
    doc["extensionsUsed"].append(extension)
    doc["extensions"] = {extension: dict(lights=lights)}
    first = len(doc["nodes"])
    doc["nodes"].extend([camera, *nodes])
    doc["scenes"][doc["scene"]]["nodes"].extend(range(first, len(doc["nodes"])))
    files["camera.gltf"] = json.dumps(doc).encode()
    # Keep the exact input quaternions, JSON separators and scalar types from A01.
    camera["rotation"] = [0, .7071067811865475, 0, .7071067811865476]
    for name, x in (("camera0", 9), ("camera3", 3), ("wallcamera2", -3)):
        camera["translation"][0] = x
        files[name+".gltf"] = json.dumps(doc).encode()
    camera["translation"][0] = 9
    for index in (1, 2):
        doc["materials"][index].update(alphaMode="MASK", alphaCutoff=.5)
    files["frontier-masked.gltf"] = json.dumps(doc, separators=(",", ":")).encode()
    expected = {key:sha(data) for key,data in files.items()}
    require(collection_id(expected) == SPONZA_ID, "Sponza inputs differ from the A01 reference")
    output.mkdir(parents=True)
    for name, data in files.items():
        target = output/name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        require(sha(target.read_bytes()) == expected[name], "incomplete fixture "+name)
    print(len(files), "matched Sponza files", SPONZA_ID)




def fixtures(views,scene,environment):
    files={ENV:environment.read_bytes()}
    for gltf in [views/(v+".gltf") for v in VIEWS]+[scene]:
        blob=gltf.read_bytes()
        files[gltf.name]=blob
        for name,data in local_assets(json.loads(blob),gltf.parent):
            require(files.setdefault(name,data)==data,"conflicting fixture "+name)
    return files


def collection_id(records):
    return sha(json.dumps(records,sort_keys=True,separators=(",",":")).encode())


def pack(args):
    base=git("rev-parse","--verify",args.baseline+"^{commit}").decode().strip()
    head=git("rev-parse","HEAD").decode().strip()
    data=fixtures(args.views,args.scene,args.environment)
    # Freeze the generated mesh bytes and the exact absolute motion
    # matrices once. Do not regenerate them with another host's libm.
    from frontier_fixtures import generate
    with tempfile.TemporaryDirectory() as temp:
        folder=Path(temp)
        generate(folder)
        from types import SimpleNamespace
        from frontier_cache import cache_room
        cache_room(SimpleNamespace(scenes=folder))
        data["roughRoom.gltf"]=(folder/"roughRoom.gltf").read_bytes()
        for fixture in ("glass","mirror","window"):
            for kind in ("gltf","bin","json"):
                key=fixture+"."+kind
                data[key]=(folder/key).read_bytes()
    require(args.scene.name=="camera.gltf","use the canonical system fixture")
    sources={"baseline":source(base),"candidate":current()}
    files={"collect.py":Path(__file__).read_bytes()}
    files.update({"assets/"+key:val for key,val in data.items()})
    for tree,items in sources.items():
        files.update({tree+"/"+key:val for key,val in items.items()})
    hashes={k:sha(v) for k,v in files.items()}
    ids={t:collection_id({k:sha(v) for k,v in items.items()}) for t,items in sources.items()}
    info=dict(version=1,baseline=base,candidate_base=head,content=ids,
              files=hashes,assets=collection_id({k:sha(v) for k,v in data.items()}))
    files["manifest.json"]=(json.dumps(info,sort_keys=True,indent=2)+"\n").encode()
    require(len({k.casefold() for k in files})==len(files),"case-insensitive path collision")
    args.archive.parent.mkdir(parents=True,exist_ok=True)
    with ZipFile(args.archive,"x",ZIP_DEFLATED) as dest:
        for path in sorted(files):
            dest.writestr(ZipInfo(path),files[path],compress_type=ZIP_DEFLATED)
    with ZipFile(args.archive) as archive:
        check(archive.read)
    print("Entries",len(files),"zip SHA-256",sha(args.archive.read_bytes()))


def check(read):
    data=json.loads(read("manifest.json"))
    require(data["version"]==1,"unsupported package")
    inventory=data["files"]
    for key,expected in inventory.items():
        require(sha(read(checked(key)))==expected,"changed input "+key)
    for role in (*TREES,"assets"):
        values={key[len(role)+1:]:val for key,val in inventory.items() if key.startswith(role+"/")}
        expected=data["assets"] if role=="assets" else data["content"][role]
        require(values and collection_id(values)==expected,"invalid source or fixture record "+role)
    for tree in TREES:
        for name in ("CMakeLists.txt","tests/render/frontier_preview.py","tests/render/frontier_capabilities.py",
                     "tests/render/frontier_scheduling.py","tools/viewer/Viewer.cpp"):
            require(tree+"/"+name in inventory,"incomplete source package")
    frozen=[v+"."+k for v in ("glass","mirror","window") for k in ("gltf","bin","json")]
    for name in [v+".gltf" for v in VIEWS]+["camera.gltf","roughRoom.gltf",ENV]+frozen:
        require("assets/"+name in inventory,"missing fixture "+name)
    return data


def command(cmd,folder,log,env):
    cmd=list(map(str,cmd))
    with (folder/"commands.jsonl").open("a",encoding="utf8") as stream:
        stream.write(json.dumps(cmd)+"\n")
    with (folder/(log+".log")).open("wb") as stream:
        proc=subprocess.run(cmd,stdout=stream,stderr=subprocess.STDOUT,env=env,cwd=folder)
    require(proc.returncode==0,f"{log} failed with code {proc.returncode}")


def save(path,data):
    path.write_text(json.dumps(data,indent=2)+"\n",encoding="utf8")


def check_payload(archive, expected):
    names = archive.namelist()
    require(len(names)==len({k.casefold() for k in names}),"duplicate addon entry")
    for name,value in expected.items():
        entry = "mgip_live/"+name
        require(entry in names and sha(archive.read(entry))==value,"addon mismatch "+name)


def verify_addon(build, src, nrd, environment):
    # Compare against build inputs, not only the temporary staging directory.
    files = {"MGIPNative.dll":build/"MGIPNative.dll",
             "MGIPShaders.cbor":build/"addon/mgip_live/MGIPShaders.cbor",
             "NRD.dll":nrd/"_Bin/NRD.dll","NRD-LICENSE.txt":nrd/"LICENSE.txt",
             "__init__.py":src/"tools/blender/mgip_live.py",
             "resources/texture/environment/"+ENV:environment}
    expected = {name:sha(path.read_bytes()) for name,path in files.items()}
    with ZipFile(build/"MGIP-Live.zip") as archive:
        check_payload(archive,expected)
    return expected


def material_layout(archive, *, extended):
    # This element stride is separate from the descriptor count. Both RT
    # programs index the host GPUMaterialData array by instance ID.
    fields="baseColorFactor emissiveFactor pbrFactors alphaAndWorkflow textureIndices0 textureIndices1".split()
    if extended:
        fields.extend(["optical","sigma","layerTextures"])
    for key in ("shader.frontier_hybrid.slang/compute/frontierHybridMain",
                "shader.frontier_pt.slang/compute/CS_ReferencePathTrace"):
        for target in ("spv","dx"):
            entry=archive[key][target]
            params={p["name"]:p for p in entry["parameters"]}
            layout=params["introMaterials"]["type"]["resultType"]["fields"]
            require([item["name"] for item in layout]==fields,key+" "+target+" changed material fields")
            for i,item in enumerate(layout):
                offset=item["binding"]
                vector=item["type"]
                kind="int32" if i in (4,5,8) else "float32"
                require(offset["offset"]==16*i and offset["size"]==16 and
                        vector["elementCount"]==4 and vector["elementType"]["scalarType"]==kind,
                        key+" "+target+" changed material field "+fields[i])
    return dict(bytes=16*len(fields),offsets={name:16*i for i,name in enumerate(fields)})


def shader_interfaces(archive):
    """Follow correlateBindings, keeping only descriptors used by this entry point."""
    def slots(parameter):
        return parameter.get("bindings", [parameter["binding"]] if "binding" in parameter else [])

    interfaces={}
    for key,record in archive.items():
        dx=record["dx"]
        point,=dx["entryPoints"]
        spv=record["spv"]
        require(point.get("threadGroupSize")==spv["entryPoints"][0].get("threadGroupSize"),
                "DXIL and SPIR-V thread group size mismatch "+key)
        logical={p["name"]:p for p in spv["parameters"]}
        native={p["name"]:p for p in dx["parameters"]}
        native.update({p["name"]:p for p in point.get("bindings",[])})
        params={}
        ranges={}
        for name,param in native.items():
            for binding in slots(param):
                if not binding.get("used",1):
                    continue
                where=key+" "+name
                source=slots(logical.get(name,{}))
                require(source and source[0]["kind"] in ("pushConstantBuffer","descriptorTableSlot"),
                        "missing logical binding "+where)
                kind=binding["kind"]
                space=binding.get("space",0)
                start=binding.get("index",0)
                count=binding.get("count",1)
                end=2**32 if count=="unbounded" else start+int(count)
                require(0<=start<end<=2**32,"invalid register range "+where)
                used=ranges.setdefault((kind,space),[])
                for low,high in used:
                    require(end<=low or start>=high,"overlapping DXIL registers "+where)
                used.append((start,end))
                slot=source[0]
                params.setdefault(name,[]).append([slot["kind"],slot.get("space",0),slot.get("index",0),
                                                   kind,space,start,count])
        interfaces[key]=dict(threads=point.get("threadGroupSize"),bindings=params)
    require(interfaces,"no shader variants")
    return interfaces


def compare_interfaces(old,new):
    missing=sorted(set(old)-set(new))
    require(not missing,"lost shader variants "+str(missing))
    added={}
    for name,previous in old.items():
        current=new[name]
        require(previous["threads"]==current["threads"],"thread group changed "+name)
        for resource,binding in previous["bindings"].items():
            require(current["bindings"].get(resource)==binding,"changed binding "+name+" "+resource)
        fresh={k:v for k,v in current["bindings"].items() if k not in previous["bindings"]}
        if fresh:
            added[name]=fresh
    return dict(baseline=len(old),candidate=len(new),added_bindings=added,
                added_variants={k:new[k] for k in sorted(set(new)-set(old))})


def compare_archives(before,after,output):
    archives=[json.loads(p.read_text(encoding="utf8")) for p in (before,after)]
    result=compare_interfaces(*(shader_interfaces(a) for a in archives))
    result["materials"]=[material_layout(a,extended=bool(i)) for i,a in enumerate(archives)]
    result["inputs"]=[sha(p.read_bytes()) for p in (before,after)]
    save(output,result)
    print(result["baseline"],"baseline variants preserved in",result["candidate"],
          "candidate variants,",len(result["added_bindings"]),"variants with additional bindings")


def test_interfaces():
    # Slots and counts matter even when the entry point and register names agree.
    def fixture(offset=4,count=2,slot=1,threads=64):
        point=dict(threadGroupSize=[threads,1,1],
                   bindings=[dict(name="a",binding=dict(kind="shaderResource",index=2,count=2)),
                             dict(name="b",binding=dict(kind="shaderResource",index=offset,count=count))])
        logical=[dict(name=k,binding=dict(kind="descriptorTableSlot",index=i)) for k,i in (("a",0),("b",slot))]
        return shader_interfaces(dict(main=dict(dx=dict(parameters=[],entryPoints=[point]),
                                                 spv=dict(parameters=logical,entryPoints=[dict(threadGroupSize=[threads,1,1])]))))
    original=fixture()
    require(compare_interfaces(original,fixture())["added_bindings"]=={},"identical bindings changed")
    trials=[lambda:{},lambda:fixture(slot=3),lambda:fixture(offset=6),
            lambda:fixture(offset=3),lambda:fixture(count=1),lambda:fixture(threads=32)]
    for trial in trials:
        try:
            compare_interfaces(original,trial())
        except ValueError:
            continue
        raise AssertionError("accepted incompatible shader layout")
    print(len(trials),"incompatible shader layouts rejected")


def test_material_layout(archive):
    checked=0
    for record in archive.values():
        for target in ("spv","dx"):
            for param in record[target]["parameters"]:
                if param["name"]!="introMaterials":
                    continue
                # Exercise both raw reflection formats without altering the archive on disk.
                layout=param["type"]["resultType"]["fields"][-1]["binding"]
                layout["offset"]-=4
                try:
                    material_layout(archive,extended=True)
                except ValueError as error:
                    require("changed material field" in str(error),"unexpected failure "+str(error))
                    checked+=1
                else:
                    raise AssertionError("accepted shifted material data")
                finally:
                    layout["offset"]+=4
    require(checked>=4,"missing ray material layouts")
    print(checked,"shifted material fields rejected")


def negative_tests(read):
    test_interfaces()
    check(read)
    for key in ("assets/camera.gltf","assets/sponza.bin","assets/"+ENV,
                "candidate/shaders/shader.frontier_hybrid.slang","baseline/src/integration/RenderHost.cpp"):
        try:
            check(lambda n:read(n)+b"!" if n==key else read(n))
        except ValueError as error:
            require(str(error)=="changed input "+key,"wrong failure "+str(error))
        else:
            raise AssertionError("accepted changed input "+key)
    print("5 mutated assets and sources rejected")
    expected={"__init__.py":sha(b"code"),"NRD.dll":sha(b"runtime")}
    for case in ("changed","missing","duplicate"):
        with ZipFile(io.BytesIO(),"w") as z:
            z.writestr("mgip_live/__init__.py",b"other" if case=="changed" else b"code")
            if case!="missing":
                z.writestr("mgip_live/NRD.dll",b"runtime")
            if case=="duplicate":
                z.writestr("mgip_live/nrd.dll",b"other")
            try:
                check_payload(z,expected)
            except ValueError as error:
                require(str(error).startswith(("addon mismatch ","duplicate addon entry")),str(error))
            else:
                raise AssertionError("accepted "+case+" addon data")
    print("3 invalid addon archives rejected")


def capture(root,info,args):
    require(sys.platform=="win32","X01 requires Windows and D3D12")
    out=args.output.resolve()
    require(not out.exists(),"use a new output directory")
    nrd=args.nrd.resolve(strict=True)
    runtime=nrd/"_Bin/NRD.dll"
    assets=root/"assets"
    env=dict(os.environ,MGIP_ENVIRONMENT_PATH=str(assets/ENV),MGIP_STRICT_HDR="1",
             MGIP_FRONTIER_STATS="1",MGIP_FRONTIER_DENOISER="reblur")
    out.mkdir(parents=True)
    save(out/"system.json",dict(os=platform.platform(),machine=platform.machine(),python=sys.version,
                                runtime=sha(runtime.read_bytes()),manifest=info,
                                sdk={name:env.get(name) for name in ("WindowsSDKVersion","VisualStudioVersion",
                                   "VCToolsVersion","VULKAN_SDK","Slang_ROOT")}))
    command(["powershell.exe","-NoProfile","-Command",
             "$ErrorActionPreference='Stop'; Get-CimInstance Win32_VideoController | "
             "Select-Object Name,DriverVersion,PNPDeviceID | ConvertTo-Json"],out,"gpu",env)
    command(["cmake","--version"],out,"cmake",env)
    for role in TREES:
        src=root/role
        dest=out/role
        dest.mkdir()
        build=dest/"build"
        command(["cmake","-S",src,"-B",build,"-G","Ninja","-DCMAKE_BUILD_TYPE=Release",
                 "-DDEMO_ENABLE_TRACY=OFF","-DBUILD_TESTING=ON",
                 "-DMGIP_BLENDER_ENVIRONMENT="+(assets/ENV).as_posix(),
                 "-DDEMO_ENABLE_D3D12=ON","-DUSE_SLANG=ON","-DMGIP_NRD_ROOT="+nrd.as_posix()],
                dest,"configure",env)
        tests=COMMON_TESTS+(("frontier_budget","frontier_dag","frontier_residency","frontier_shader_archive") if role=="candidate" else ())
        command(["cmake","--build",build,"--config","Release","--target","MGIPViewer",
                 *(t+"_tests" for t in tests)],dest,"build",env)
        command(["ctest","--test-dir",build,"-C","Release","--output-on-failure","--no-tests=error"],
                dest,"ctest",env)
        testlog=(dest/"ctest.log").read_text(errors="replace")
        expected_tests = set(tests)
        if role == "candidate":
            expected_tests.add("frontier_dag_gpu")
        passed = set(re.findall(r"Test\s+#\d+:\s+(\S+)\s+\.+\s+Passed\b", testlog))
        require(passed >= expected_tests, "missing successful CTest results "+str(sorted(expected_tests-passed)))
        require("100% tests passed" in testlog, "incomplete CTest run")
        exe=next((p for p in [build/"Release/MGIPViewer.exe",build/"MGIPViewer.exe"] if p.is_file()),None)
        require(exe and (exe.parent/"NRD.dll").is_file(),"viewer or NRD runtime missing")
        require(sha((exe.parent/"NRD.dll").read_bytes())==sha(runtime.read_bytes()),"different NRD runtime")
        cache=(build/"CMakeCache.txt").read_text(errors="replace")
        save(dest/"build.json",dict(source=info["content"][role],viewer=sha(exe.read_bytes()),
             ctest=sorted(passed), sdk_files={name:sha((nrd/name).read_bytes()) for name in
                        ("Include/NRD.h","Shaders/NRD.hlsli","Shaders/NRDConfig.hlsli")},
             toolchain=[s for s in cache.splitlines() if s.startswith(("CMAKE_CXX_COMPILER:",
                 "CMAKE_GENERATOR:","CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION:","Slang_SLANGC_EXECUTABLE:",
                 "MGIP_NRD_ROOT:","DEMO_DXC_EXECUTABLE:","CMAKE_SYSTEM_VERSION:","DEMO_ENABLE_D3D12:"))]))
        scripts=src/"tests/render"
        command([sys.executable,scripts/"frontier_preview.py",exe,*(assets/(v+".gltf") for v in VIEWS),
                 "--output",dest/"views"],dest,"views",env)
        for test in ("scheduling","capabilities"):
            command([sys.executable,scripts/("frontier_"+test+".py"),exe,assets/"camera.gltf",
                     dest/test],dest,test,env)
        frames=list((dest/"views").glob("*.pfm.json"))
        require(len(frames)==44,"incomplete HDR captures")
        for f in frames:
            frame=json.loads(f.read_text())
            require(frame["backend"]=="d3d12" and frame["camera"]=="scene","unexpected backend or view")
            if frame["mode"]=="HybridRT":
                require(frame["denoiser"]=="REBLUR_DIFFUSE_SPECULAR","unexpected denoiser")
        check(lambda name:(root/name).read_bytes())
        save(dest/"capture.json",dict(captured=True,files={
            str(f.relative_to(dest).as_posix()):sha(f.read_bytes()) for group in ("views","scheduling","capabilities")
            for f in (dest/group).rglob("*") if f.is_file()}))

    command([sys.executable, root/"candidate/tests/render/frontier_baseline.py", out/"candidate/views",
             "--reference", out/"baseline/views", "--backend", "d3d12", "--versions", out/"revisions"],
            out, "revisions", env)
    command([sys.executable, root/"candidate/tests/render/frontier_baseline.py", out/"candidate/capabilities",
             "--reference", out/"baseline/capabilities", "--backend", "d3d12", "--systems", out/"revisions/systems",
             "--scheduling", out/"baseline/scheduling", out/"candidate/scheduling"], out, "systems", env)

    if args.addons:
        for role in TREES:
            dest=out/role
            build=dest/"build"
            command(["cmake","--build",build,"--config","Release","--target","MGIPBlenderAddon"],
                    dest,"addon",env)
            package=build/"addon/mgip_live/MGIPShaders.cbor"
            require(package.is_file() and package.stat().st_size>0,"missing packaged D3D12 shaders")
            payload=verify_addon(build,root/role,nrd,assets/ENV)
            verifier=out/"candidate/build/frontier_shader_archive_tests.exe"
            inventory=dest/"interfaces.json"
            command([verifier,"--verify",package,root/role/"src/rhi/d3d12/BlenderShaders.txt",
                     build/"_autogen",root/role/"shaders",inventory],dest,"verify-addon",env)
            save(dest/"addon.json",dict(shaders=sha(package.read_bytes()),bytes=package.stat().st_size,
                 files=payload,zip=sha((build/"MGIP-Live.zip").read_bytes()),interfaces=sha(inventory.read_bytes())))
        compare_archives(out/"baseline/interfaces.json",out/"candidate/interfaces.json",out/"revisions/interfaces.json")
    check(lambda name:(root/name).read_bytes())


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    sub=parser.add_subparsers(dest="action",required=True)
    package=sub.add_parser("pack")
    package.add_argument("archive",type=Path)
    package.add_argument("--views",type=Path,default=Path("out/ddgi-check"))
    package.add_argument("--scene",type=Path,default=Path("out/sponza/camera.gltf"))
    package.add_argument("--environment",type=Path,default=os.getenv("MGIP_ENVIRONMENT_PATH"))
    package.add_argument("--baseline",default=BASE)
    scene=sub.add_parser("prepare", help="rebuild the five original Sponza camera fixtures")
    scene.add_argument("source", type=Path, help="original Sponza glTF next to its textures and BIN")
    scene.add_argument("output", type=Path, help="new destination directory")
    sub.add_parser("check")
    sub.add_parser("negative-tests")
    compare=sub.add_parser("interfaces",help="compare exported DXIL and SPIR-V bindings from two addon builds")
    compare.add_argument("before",type=Path)
    compare.add_argument("after",type=Path)
    compare.add_argument("output",type=Path)
    win=sub.add_parser("capture")
    win.add_argument("output",type=Path)
    win.add_argument("--nrd",type=Path,required=True)
    win.add_argument("--addons",action="store_true",help="also build both offline Blender packages")
    args=parser.parse_args()
    if args.action=="prepare":
        prepare_sponza(args.source,args.output)
        return
    if args.action=="interfaces":
        compare_archives(args.before,args.after,args.output)
        return
    if args.action=="pack":
        require(args.environment,"set MGIP_ENVIRONMENT_PATH")
        pack(args)
        return
    root=Path(__file__).resolve().parent
    info=check(lambda name:(root/name).read_bytes())
    if args.action=="negative-tests":
        negative_tests(lambda name:(root/name).read_bytes())
    if args.action=="capture":
        capture(root,info,args)
    print("Checked source trees and assets",info["content"],info["assets"])


if __name__=="__main__":
    main()
