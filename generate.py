"""Configure Opticks from any working directory. Requires Python 3.10+."""
import argparse
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parent
PROJECTS = ROOT / "projects"
ANDROID = ROOT / "platforms/android"
STUDIO = PROJECTS / "android"
GRADLE_FILES = ("settings.gradle", "build.gradle", "app/build.gradle", "gradlew", "gradlew.bat",
                "gradle/wrapper/gradle-wrapper.jar", "gradle/wrapper/gradle-wrapper.properties")
IDE = {"windows": "vs", "android": "android-studio", "macos": "xcode", "ios": "xcode"}
GENERATORS = {"ninja": "Ninja", "vs": "Visual Studio 17 2022", "xcode": "Xcode"}


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("platform", choices=[*IDE, "vs", "android-studio", "xcode"],
                        help="vs, android-studio and xcode are IDE shortcuts (xcode defaults to macOS)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--ide", action="store_true", help="use the native IDE for the platform")
    mode.add_argument("-g", "--generator", choices=[*GENERATORS, "android-studio"])
    parser.add_argument("--config", choices=["Debug", "Release"], default="Debug", help="Ninja only")
    parser.add_argument("--simulator", action="store_true", help="target the iOS simulator")
    parser.add_argument("--sdk", type=Path, help="Android SDK root")
    parser.add_argument("--assets", type=Path, help="prepared Android Studio asset directory")
    parser.add_argument("--deps", type=Path, help="existing CMake _deps sources")
    parser.add_argument("--ozz", type=Path, help="Ozz source directory for Android")
    parser.add_argument("-D", dest="defines", action="append", default=[], metavar="KEY=VALUE")
    parser.add_argument("--dry-run", action="store_true", help="print the plan without writing files")
    args = parser.parse_args(argv)
    if args.platform not in IDE:
        if args.generator:
            parser.error("use a platform with --generator")
        args.generator = args.platform
        args.platform = {"vs": "windows", "android-studio": "android", "xcode": "macos"}[args.platform]
    args.generator = args.generator or (IDE[args.platform] if args.ide else "ninja")
    if args.generator not in ("ninja", IDE[args.platform]):
        parser.error("incompatible generator for this platform")
    if args.simulator and args.platform != "ios":
        parser.error("--simulator requires ios")
    if args.platform != "android" and (args.sdk or args.ozz):
        parser.error("--sdk and --ozz require android")
    if args.assets and args.generator != "android-studio":
        parser.error("--assets requires Android Studio")
    if args.generator == "android-studio" and args.defines:
        parser.error("use Gradle properties for Android Studio")
    if any(not re.fullmatch(r"[A-Za-z_]\w*=.+", item) for item in args.defines):
        parser.error("expected -DKEY=VALUE")
    return args


def android_sdk(args):
    home = Path.home()
    default = {"Windows": home / "AppData/Local/Android/Sdk",
               "Darwin": home / "Library/Android/sdk"}.get(platform.system(), home / "Android/Sdk")
    sdk = args.sdk or os.getenv("ANDROID_HOME") or os.getenv("ANDROID_SDK_ROOT")
    local = STUDIO / "local.properties"
    if not local.exists():
        local = ANDROID / "local.properties"
    if not sdk and local.exists():
        match = re.search(r"(?m)^sdk\.dir\s*=\s*(.+)$", local.read_text(encoding="utf8"))
        if match:
            sdk = match[1].strip().replace("\\:", ":").replace("\\\\", "/")
    sdk = Path(sdk or default).expanduser().resolve()
    gradle = (ANDROID / "app/build.gradle").read_text(encoding="utf8")
    version = re.search(r'ndkVersion\s+"([\d.]+)"', gradle)[1]
    toolchain = sdk / "ndk" / version / "build/cmake/android.toolchain.cmake"
    if not args.dry_run and not toolchain.is_file():
        raise ValueError(f"Missing {toolchain}. Install NDK {version} or pass --sdk.")
    return sdk, toolchain


def configure_studio(args):
    sdk, _ = android_sdk(args)
    props = {"sdk.dir": sdk.as_posix()}
    for key, path in (("opticksAssets", args.assets), ("opticksDeps", args.deps), ("opticksOzz", args.ozz)):
        if path:
            props[key] = path.resolve().as_posix()
    if args.assets and not args.dry_run and not (args.assets / "Lighting/quality.txt").is_file():
        raise ValueError("--assets must point to a prepared package-.../assets directory")
    file = STUDIO / "local.properties"
    if shutil.which("cmake"):
        version = subprocess.check_output(["cmake", "--version"], text=True).split()[2]
        if re.fullmatch(r"\d+\.\d+\.\d+", version):
            props["opticksCmakeVersion"] = version
    data = file.read_text(encoding="utf8") if file.exists() else ""
    for key, value in props.items():
        pattern = rf"(?m)^{re.escape(key)}\s*=.*$"
        line = f"{key}={value}"
        if re.search(pattern, data):
            data = re.sub(pattern, lambda _: line, data)
        else:
            data = data.rstrip() + ("\n" if data.strip() else "") + line + "\n"
        print(line)
    if not args.dry_run:
        for name in GRADLE_FILES:
            dest = STUDIO / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ANDROID / name, dest)
        if os.name != "nt":
            wrapper = STUDIO / "gradlew"
            wrapper.chmod(wrapper.stat().st_mode | 0o111)
        file.write_text(data, encoding="utf8")
    print("Open in Android Studio:", STUDIO)


def cmake_command(args):
    target, gen = args.platform, args.generator
    name = "ios-simulator" if args.simulator else target
    out = PROJECTS / name / gen
    opts = {"DEMO_ENABLE_TRACY": "OFF", "USE_SLANG": "ON"}
    if gen == "ninja":
        out /= args.config
        opts["CMAKE_BUILD_TYPE"] = args.config
    cmd = ["cmake", "-S", str(ROOT), "-B", str(out), "-G", GENERATORS[gen]]
    if target == "windows":
        if gen == "vs":
            cmd.extend(["-A", "x64"])
        opts.update(DEMO_ENABLE_D3D12="ON", DEMO_ENABLE_VULKAN="ON")
        if os.getenv("MGIP_NRD_ROOT"):
            opts["MGIP_NRD_ROOT"] = os.environ["MGIP_NRD_ROOT"]
    elif target == "android":
        _, toolchain = android_sdk(args)
        opts.update(CMAKE_TOOLCHAIN_FILE=toolchain.as_posix(), ANDROID_ABI="arm64-v8a",
                    ANDROID_PLATFORM="android-30", ANDROID_STL="c++_shared",
                    MGIP_TILE_DEFERRED="ON", MGIP_DEPTH_PYRAMID="ON", MGIP_PLAYBACK_HEIGHT="900",
                    MGIP_GPU_SKINNING="ON" if args.ozz else "OFF")
        if args.ozz:
            opts["FETCHCONTENT_SOURCE_DIR_OZZ"] = args.ozz.resolve().as_posix()
        if os.getenv("VULKAN_SDK"):
            opts["DEMO_VULKAN_HEADER_DIR"] = (Path(os.environ["VULKAN_SDK"]) / "include").as_posix()
    else:
        opts.update(DEMO_ENABLE_METAL4="ON", DEMO_ENABLE_VULKAN="OFF",
                    CMAKE_OSX_DEPLOYMENT_TARGET="26.0")
        if target == "ios":
            opts.update(CMAKE_SYSTEM_NAME="iOS", CMAKE_OSX_SYSROOT="iphonesimulator" if args.simulator else "iphoneos")
    if args.deps:
        for lib in ("glm", "meshoptimizer", "tinygltf", "volk", "vulkanmemoryallocator", "sdl"):
            source = args.deps.resolve() / (lib + "-src")
            if source.is_dir():
                opts["FETCHCONTENT_SOURCE_DIR_" + lib.upper()] = source.as_posix()
    opts.update(item.split("=", 1) for item in args.defines)
    return cmd + [f"-D{k}={v}" for k, v in opts.items()], out


def main(argv=None):
    args = parse_args(argv)
    if args.generator == "android-studio":
        configure_studio(args)
        return 0
    cmd, out = cmake_command(args)
    print(subprocess.list2cmdline(cmd), flush=True)
    if args.dry_run:
        return 0
    if args.platform in ("macos", "ios") and sys.platform != "darwin":
        raise ValueError("Apple targets require macOS and Xcode with the Apple SDK.")
    if args.platform == "windows":
        if os.name != "nt":
            raise ValueError("Windows targets require a Windows host.")
        if args.generator == "ninja" and not shutil.which("cl"):
            raise ValueError("Run Windows Ninja from an x64 Visual Studio Developer shell.")
    subprocess.run(cmd, check=True)
    print("Generated:", out)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except subprocess.CalledProcessError as exc:
        sys.exit(exc.returncode)
    except (OSError, ValueError) as exc:
        sys.exit(str(exc))
