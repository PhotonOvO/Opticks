# Building the Opticks renderers and hosts

The starting point was MGIPV2 revision `bd9aa08`. Build from this checkout. Build trees and generated shader headers are local to each platform.

| Directory | Role |
| --- | --- |
| `src/render/renderer`, `src/render/pipelines`, `src/render/features` | Mobile, HMobile and Frontier, their passes and feature composition |
| `src/render/graph`, `src/render/frame`, `src/render/gpu_scene` | Pass execution, frame ownership and uploaded scene data |
| `src/rhi`, `src/core`, `shaders`, `cmake` | Vulkan, D3D12 and Metal 4, shared utilities and shader compilation |
| `src/loader`, `src/scene`, `src/animation` | Asset loading, CPU scene updates and Ozz animation |
| `src/integration`, `tools/viewer`, `tools/blender` | Windows host API, feature controls, standalone viewer and Blender integration |
| `src/app`, `platforms/android`, `tools/android` | Android NativeActivity, Android build and device measurements |

The CMake library target is `Opticks::Renderer`. Hosts may override preset values. The original desktop demo, editor, development harnesses, historical plans and local captures are outside this repository.

## Assets

Use [Opticks_Assets](https://huggingface.co/datasets/PHOTOvO/Opticks_Assets) under `resources`. Either run `python tools/download_assets.py resources` with huggingface_hub installed, or create a junction to an existing data directory. Skip both steps if a link already exists. Never check the assets into Git. Configure after linking assets so the Blender package can include its environment map.

## Project generation

Run `generate.py` from the repository root with Python 3.10 or newer. Generated files live in `projects/` and are ignored by Git. The default generator is Ninja. Add `--ide` for the platform IDE.

| Command | Open or build |
| --- | --- |
| `python generate.py windows --ide` | `projects/windows/vs/Opticks.sln` (VS 2022 x64) |
| `python generate.py android --ide` | Open `projects/android` in Android Studio |
| `python generate.py macos --ide` | `projects/macos/xcode/Opticks.xcodeproj` |
| `python generate.py ios --ide` | `projects/ios/xcode/Opticks.xcodeproj` |
| `python generate.py ios --simulator --ide` | `projects/ios-simulator/xcode/Opticks.xcodeproj` |
| `python generate.py windows --config Release` | `cmake --build projects/windows/ninja/Release --target MGIPViewer` |

Use `--dry-run` to inspect a plan. Ninja keeps Debug and Release separate. Visual Studio and Xcode support multiple configurations in one project. Run Windows Ninja from an x64 Visual Studio developer shell. Apple projects require macOS and Xcode and contain renderer library targets. For CMake, pass definitions such as `-DBUILD_TESTING=ON` or `-DSlang_ROOT=...`.

Android Studio uses the Gradle templates in `platforms/android`. Edit the templates and rerun the generator to update the project. C++ sources and the Android manifest remain in the source tree. The generator reads ANDROID_HOME or ANDROID_SDK_ROOT, or accepts `--sdk`. Supply the prepared scene with `--assets`, and optionally `--deps` and `--ozz`. Local paths persist in the generated local.properties. Android Ninja configures the native library only.

## Windows x64

Use a Visual Studio 2022 developer shell with CMake 3.27 or later, Ninja, Python, Git and the Vulkan SDK. Set Slang_ROOT to a Slang SDK directory when automatic discovery is unavailable. Enable DX12 and supply an external NRD 4.18.0 SDK with embedded DXIL for Frontier denoising. The SDK root contains Include, Shaders, _Bin and LICENSE.txt. Dependency downloads require network access unless local sources are supplied.

```powershell
cmake -S . -B out/win -G Ninja -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON -DDEMO_ENABLE_TRACY=OFF -DDEMO_ENABLE_D3D12=ON "-DMGIP_NRD_ROOT=$env:MGIP_NRD_ROOT"
cmake --build out/win --target all MGIPViewer MGIPBlenderAddon
ctest --test-dir out/win --output-on-failure
./out/win/MGIPViewer.exe --list
./out/win/MGIPViewer.exe resources/scene/CornellBox/CornellBox.gltf --output out/mobile.png pipeline=Mobile
./out/win/MGIPViewer.exe resources/scene/CornellBox/CornellBox.gltf --output out/frontier.png pipeline=Frontier
```

Wait for shader packaging to finish before launching the Viewer from the same build tree. Install `out/win/MGIP-Live.zip` in Blender 5.2. The [Blender guide](../tools/blender/README.md) describes native tests and viewport controls. The add-on is for interactive viewport rendering.

## Android arm64

The standalone packager uses Android SDK 35, build tools 35.0.0, NDK 28.2.13676358, Java, CMake, Ninja, Python and the Vulkan SDK. Install NumPy, Pillow, OpenEXR and embreex for the lighting bake. Run from the repository root in PowerShell.

```powershell
./tools/android/build_m60.ps1 -Build "$PWD/out/android" -Profile tilehiz -BistroML -Quality Quality
```

This builds DemoAndroid and packages the camera, static probe, lights, compressed scene and animated actor into a debug-signed APK. The script prints the prepared asset directory. The [Android guide](../tools/android/M60.md) covers alternate tiers, dependency caches and profiling.

The Gradle host uses the same prepared assets. Run `python generate.py android --ide --assets <prepared-assets-directory>`, then run `./gradlew.bat :app:assembleDebug` from `projects/android`. Set ANDROID_HOME and JAVA_HOME first. Optional properties are `opticksCmakeVersion`, `opticksDeps` (a CMake dependency source cache) and `opticksOzz` (an Ozz source tree).

## Platform coverage

Windows builds exercise the Viewer and Blender integrations. Android builds exercise Mobile Vulkan. Real Metal 4 compilation and execution require an Apple machine, Xcode and an appropriate SDK. There is no standalone Apple application target in this migration.
