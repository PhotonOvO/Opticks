"""Mac-hosted Win64 build and package preflight. Never reports a Windows GPU run.

Use a configured Metal + NRD build for pinned Slang/dependency sources and
the host CBOR reader. Pass the extracted llvm-mingw UCRT distribution root.
The cross build deliberately uses D3D12 only. X01 still needs both Windows
MSVC builds with their regular SDKs, CTest and actual D3D12 captures.
"""
import argparse
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys

from frontier_platform import (COMMON_TESTS, command, material_layout, require, save, shader_interfaces,
                               test_material_layout, verify_addon)
from frontier_preview import digest

ROOT = Path(__file__).resolve().parents[2]
TESTS = (*COMMON_TESTS,"frontier_budget","frontier_dag","frontier_residency","frontier_shader_archive")
LINK = ("-DCMAKE_EXE_LINKER_FLAGS=-static","-DCMAKE_SHARED_LINKER_FLAGS=-static")
ROLES = ("MGIPViewer.exe","MGIPNative.dll","MGIPShaderBuild.exe","NRD.dll")


def cache(path):
    return {s.split(":",1)[0]:s.split("=",1)[1] for s in (path/"CMakeCache.txt").read_text().splitlines()
            if ":" in s and "=" in s and not s.startswith(("//","#"))}


def source(fields, key):
    name = "FETCHCONTENT_SOURCE_DIR_"+key.upper()
    path = Path(fields.get(name) or Path(fields["FETCHCONTENT_BASE_DIR"])/(key+"-src"))
    require((path/"CMakeLists.txt").is_file(),"missing dependency "+key)
    return path.resolve(strict=True)


def configure_nrd(out, host, run, cmake, dxc, jobs, config):
    # NRD writes its config and resources into its source tree. Work on an
    # isolated copy so building this DLL cannot change the Metal scheduler.
    nrd = out/"NRD"
    make = source(host,"frontier_sm")
    math = source(host,"frontier_mathlib")
    shutil.copytree(source(host,"frontier_nrd"),nrd,
                    ignore=shutil.ignore_patterns(".git","_Shaders","_Bin","_Build"))
    run("tool-config",[cmake,"-G","Ninja","-S",make/"ShaderMake","-B","tool","-DCMAKE_BUILD_TYPE=Release"])
    run("tool-build",[cmake,"--build","tool","-j",jobs,"--target","ShaderMake"])
    # NRD uses WIN32 in dependent options before its first project() call.
    run("nrd-config",[cmake,"-S",nrd,"-B","scheduler",*config,"-DWIN32:BOOL=ON",
        "-DNRD_EMBEDS_DXIL_SHADERS=ON","-DNRD_EMBEDS_DXBC_SHADERS=OFF","-DNRD_EMBEDS_SPIRV_SHADERS=OFF",
        "-DSHADERMAKE_TOOL=OFF","-DSHADERMAKE_FIND_COMPILERS=OFF","-DSHADERMAKE_PATH="+str(out/"tool/ShaderMake"),
        "-DSHADERMAKE_DXC_PATH="+str(dxc),"-DFETCHCONTENT_SOURCE_DIR_SHADERMAKE="+str(make),
        "-DFETCHCONTENT_SOURCE_DIR_MATHLIB="+str(math)])
    run("nrd-build",[cmake,"--build","scheduler","-j",jobs,"--target","NRD"])
    dll = nrd/"_Bin/NRD.dll"
    if not dll.exists():
        shutil.copyfile(nrd/"_Bin/libNRD.dll",dll)
    require("-DNRD_EMBEDS_DXIL_SHADERS=1" in (out/"scheduler/build.ninja").read_text()
            and dll.read_bytes().count(b"DXBC") >= 20,"missing NRD DXIL")
    return nrd


def build(args, home):
    out, llvm = args.output, args.llvm
    host = cache(home)
    require(Path(host["CMAKE_HOME_DIRECTORY"]).resolve()==ROOT and host["CMAKE_BUILD_TYPE"]=="Release" and
            host["MGIP_METAL_NRD"]=="ON" and host["BUILD_TESTING"]=="ON","use the local NRD Release build")
    cmake = Path(host["CMAKE_COMMAND"])
    dxc = args.dxc.resolve(strict=True)
    env = dict(os.environ,PATH=str(llvm/"bin")+os.pathsep+os.environ["PATH"])
    def run(name,cmd):
        print(name,flush=True)
        command(cmd,out,name,env)
    triple = "x86_64-w64-mingw32"
    tools = dict(C_COMPILER="clang",CXX_COMPILER="clang++",RC_COMPILER="windres",AR="ar",RANLIB="ranlib")
    paths = {k:(llvm/"bin"/(triple+"-"+v)) for k,v in tools.items()}
    require(all(p.is_file() for p in paths.values()),"missing llvm-mingw executables")
    out.mkdir(parents=True,exist_ok=False)
    run("compiler",[paths["CXX_COMPILER"],"--version"])
    run("dxc",[dxc,"--version"])
    run("slang",[host["Slang_SLANGC_EXECUTABLE"],"-version"])
    toolchain = out/"mingw.cmake"
    toolchain.write_text("set(CMAKE_SYSTEM_NAME Windows)\nset(CMAKE_SYSTEM_PROCESSOR x86_64)\n"+
        "".join(f'set(CMAKE_{key} "{path}")\n' for key,path in paths.items())+
        f'set(CMAKE_FIND_ROOT_PATH "{llvm/triple}")\nset(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)\n')
    config = ["-G","Ninja","-DCMAKE_BUILD_TYPE=Release","-DCMAKE_TOOLCHAIN_FILE="+str(toolchain),*LINK]
    jobs = str(args.jobs)
    nrd = configure_nrd(out,host,run,cmake,dxc,jobs,config)
    deps = ["glm","meshoptimizer","sdl","tinygltf","volk","vulkanheaders"]
    flags = ["-DFETCHCONTENT_SOURCE_DIR_"+k.upper()+"="+str(source(host,k)) for k in deps]
    if args.agility:
        # Use CMake's normal extraction and staging, including both runtime DLLs.
        folder = out/"build/_deps"
        folder.mkdir(parents=True)
        shutil.copyfile(args.agility,folder/"microsoft.direct3d.d3d12.1.619.6.nupkg")
    run("reader",[cmake,"--build",home,"--target","frontier_shader_archive_tests"])
    run("configure",[cmake,"-S",ROOT,"-B","build",*config,*flags,
        "-DSlang_ROOT="+host["Slang_ROOT"],"-DPython3_EXECUTABLE="+sys.executable,
        "-DDEMO_DXC_EXECUTABLE:FILEPATH="+str(dxc),"-DMGIP_NRD_ROOT:PATH="+str(nrd),
        "-DMGIP_BLENDER_ENVIRONMENT="+str(args.environment),"-DCMAKE_CXX_FLAGS=-fms-extensions",
        "-DDEMO_ENABLE_VULKAN=OFF","-DDEMO_ENABLE_D3D12=ON","-DUSE_SLANG=ON","-DDEMO_ENABLE_TRACY=OFF",
        "-DBUILD_TESTING=ON"])
    run("compile",[cmake,"--build","build","-j",jobs,"--target","MGIPViewer","MGIPNative","MGIPShaderBuild",
                   *(test+"_tests" for test in TESTS)])
    run("package",[cmake,"--build","build","-j",jobs,"--target","MGIPBlenderAddon"])


def inspect_pe(reader, path):
    text = subprocess.check_output([reader,"--file-headers","--coff-imports","--coff-exports",path],text=True)
    require("IMAGE_FILE_MACHINE_AMD64" in text,"unexpected machine "+path.name)
    names = re.findall(r"^\s+Name: (\S+)",text,re.M)
    imports = sorted(i.lower() for i in names if i.lower().endswith(".dll"))
    require(imports and not any(i.startswith(("libc++","libunwind","libwinpthread","libgcc","libstdc++")) for i in imports),
            "missing toolchain runtime in package for "+path.name)
    if path.name in ROLES[:2]:
        require({"dxgi.dll","d3d12.dll"}<=set(imports) and "D3D12CreateDevice" in text,"missing D3D12 imports")
    exports = {"MGIPViewer.exe":{"D3D12SDKVersion","D3D12SDKPath"},
               "MGIPNative.dll":{"mg_create","mg_submit","mg_poll","mg_destroy","mg_statistics"},
               "NRD.dll":{"GetLibraryDesc","GetComputeDispatches","CreateInstance","DestroyInstance"}}
    require(exports.get(path.name,set())<=set(names),"missing export "+path.name)
    return dict(sha256=digest(path),imports=imports)


def verify(args, home):
    out = args.output
    folder = out/"build"
    reader = args.llvm/"bin/llvm-readobj"
    flags = cache(folder)
    require(flags["DEMO_ENABLE_D3D12"]=="ON" and flags["CMAKE_BUILD_TYPE"]=="Release","wrong target")
    files = {f:inspect_pe(reader,folder/f) for f in (*ROLES,*(t+"_tests.exe" for t in TESTS))}
    for f in ("D3D12Core.dll","d3d12SDKLayers.dll"):
        require(digest(folder/"D3D12"/f)==digest(folder/"_deps/d3d12-agility/build/native/bin/x64"/f),
                "wrong staged runtime "+f)
    require(digest(folder/"NRD.dll")==digest(out/"NRD/_Bin/NRD.dll"),"wrong NRD runtime")
    cbor = folder/"addon/mgip_live/MGIPShaders.cbor"
    package = folder/"MGIP-Live.zip"
    payload = verify_addon(folder,ROOT,out/"NRD",args.environment)
    verifier = home/"frontier_shader_archive_tests"
    inventory = out/"interfaces.json"
    check = [verifier,"--verify",cbor,ROOT/"src/rhi/d3d12/BlenderShaders.txt",folder/"_autogen",ROOT/"shaders",inventory]
    result = subprocess.check_output(check,text=True).strip()
    reflected = json.loads(inventory.read_text(encoding="utf8"))
    variants = shader_interfaces(reflected)
    report = dict(native_windows_executed=False,files=files,archive=digest(cbor),zip=digest(package),addon=payload,
                  interface_hash=digest(inventory),variant_count=len(variants),
                  materials=material_layout(reflected, extended=True),
                  shaders=result,agility=digest(folder/"_deps/microsoft.direct3d.d3d12.1.619.6.nupkg"),
                  host=platform.platform(),commands=digest(out/"commands.jsonl"))
    test_material_layout(reflected)
    save(out/"preflight.json",report)
    print(result)
    print("Win64 build and packaging only. No Windows or D3D12 run.")


if __name__=="__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("metal_build",type=Path)
    parser.add_argument("llvm",type=Path)
    parser.add_argument("output",type=Path)
    parser.add_argument("--dxc",type=Path,default=shutil.which("dxc"))
    parser.add_argument("--environment",type=Path,default=os.getenv("MGIP_ENVIRONMENT_PATH"))
    parser.add_argument("--agility",type=Path,help="optional local Microsoft.Direct3D.D3D12 1.619.6 package")
    parser.add_argument("--jobs",type=int,default=6)
    parser.add_argument("--verify-only",action="store_true")
    args = parser.parse_args()
    if sys.platform!="darwin" or not args.environment or not args.dxc or args.jobs<1:
        parser.error("use a Mac with dxc, MGIP_ENVIRONMENT_PATH and a positive job count")
    args.environment = args.environment.resolve(strict=True)
    args.llvm = args.llvm.resolve(strict=True)
    args.output = args.output.resolve()
    home = args.metal_build.resolve(strict=True)
    if not args.verify_only:
        build(args,home)
    verify(args,home)
