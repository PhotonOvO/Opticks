param(
  [Parameter(Mandatory)] [string]$Build,
  [string]$Deps,
  [string]$ValidationLayer,
  [switch]$Dance,
  [switch]$Astc,
  [switch]$BistroML,
  [ValidateSet("Performance","Balanced","Quality")] [string]$Quality="Quality",
  [string]$BakePython="python",
  [string]$OzzSource,
  [string]$Sdk = "$env:LOCALAPPDATA\Android\Sdk",
  [string]$JavaHome = "$env:ProgramFiles\Android\Android Studio\jbr",
  [string]$NdkVersion = "28.2.13676358",
  [string]$VulkanSdk = $env:VULKAN_SDK,
  [ValidateSet("Debug","Release")] [string]$Config = "Release",
  [ValidateSet(720,900,1080)] [int]$Height=900,
  [ValidateSet("full","frustum","hiz","none","tile","tilehiz","tilelod")] [string]$Profile="frustum",
  [ValidateSet("Bistro","Sponza")] [string]$SceneName="Bistro",
  [int]$Jobs=10
)
$ErrorActionPreference="Stop"
$root=(Resolve-Path "$PSScriptRoot\..\..").Path
$Build=[IO.Path]::GetFullPath($Build)
$ndk="$Sdk\ndk\$NdkVersion"
$tools="$Sdk\build-tools\35.0.0"
$env:JAVA_HOME=$JavaHome
$env:PATH="$JavaHome\bin;$env:PATH"
function Invoke-CheckedTool([string]$Exe,[string[]]$Arguments) {
  & $Exe @Arguments
  if ($LASTEXITCODE) { throw "$Exe failed ($LASTEXITCODE)" }
}
Invoke-CheckedTool "python" @("$root/tools/check_pass_boundary.py","--root",$root)
$opts=@('-UFETCHCONTENT_SOURCE_DIR_IMGUI','-S',$root,'-B',$Build,'-G','Ninja',"-DCMAKE_BUILD_TYPE=$Config",
  "-DCMAKE_TOOLCHAIN_FILE=$ndk/build/cmake/android.toolchain.cmake",
  '-DANDROID_ABI=arm64-v8a','-DANDROID_PLATFORM=android-30','-DANDROID_STL=c++_shared',
  '-DDEMO_ENABLE_TRACY=OFF','-DUSE_SLANG=ON',"-DDEMO_VULKAN_HEADER_DIR=$VulkanSdk/Include",
  "-DMGIP_PLAYBACK_HEIGHT=$Height","-DMGIP_FRAME_TRACE=ON",
  "-DMGIP_DISABLE_FRUSTUM=$($Profile -eq 'none')",
  "-DMGIP_TILE_DEFERRED=$($Profile.StartsWith('tile'))",
  "-DMGIP_COMPACT_RASTER=$($Profile -ne 'full')",
  "-DMGIP_RASTER_LOD=$($Profile -eq 'tilelod')",
  "-DMGIP_DEPTH_PYRAMID=$($Profile -notin 'frustum','none','tile','tilelod')")
if ($BistroML -and $Profile -in 'tile','tilehiz' -and !$PSBoundParameters.ContainsKey("Dance")) {
  $Dance = $true
}
$opts+="-DMGIP_GPU_SKINNING=$($Dance.IsPresent)"
if ($BistroML -and $SceneName -ne "Bistro") { throw "BistroML requires Bistro" }
if ($Astc -and $SceneName -ne "Sponza" -and !$BistroML) { throw "Use -BistroML or -SceneName Sponza for ASTC" }
if ($Dance -and ($SceneName -ne "Bistro" -or $Profile -notin 'tile','tilehiz')) {
  throw "Dance requires Bistro with tile or tilehiz"
}
if ($OzzSource) { $opts+="-DFETCHCONTENT_SOURCE_DIR_OZZ=$((Resolve-Path $OzzSource).Path)" }
if ($Deps) {
  $Deps=(Resolve-Path $Deps).Path.Replace('\','/')
  foreach($lib in 'glm','meshoptimizer','tinygltf','volk','vulkanmemoryallocator') {
    $opts+="-DFETCHCONTENT_SOURCE_DIR_$($lib.ToUpperInvariant())=$Deps/$lib-src"
  }
  $opts+="-DSlang_ROOT=$Deps/Slang-windows-x86_64-2026.3.1"
}
$model=if ($BistroML) { "GLTF_Bistro_ML/bistro" } elseif ($SceneName -eq "Bistro") { "GLTF_Bistro/bistro" } else { "Sponza/Sponza" }
if (!(Test-Path "$root/resources/scene/$model.gltf")) {
  throw "Missing resources/scene/$model.gltf. Select -SceneName Sponza for Opticks_Assets. GLTF_Bistro_ML cannot replace the original Bistro workload."
}
Invoke-CheckedTool cmake $opts
Invoke-CheckedTool cmake @('--build',$Build,'--target','DemoAndroid','-j',"$Jobs")
$stage=Join-Path $Build ("package-"+[guid]::NewGuid().ToString('N'))
$lib="$stage/lib/arm64-v8a"
New-Item -ItemType Directory -Path $lib,"$stage/assets/$SceneName" | Out-Null
if ($SceneName -eq "Bistro") {
  $track = if ($BistroML) { "BistroML.camera" } else { "Bistro.camera" }
  Invoke-CheckedTool python @("$PSScriptRoot/bake_camera.py","$PSScriptRoot/$track","$stage/assets/Bistro/camera.bin")
  if ($BistroML) {
    $params=@("$PSScriptRoot/../prepare_bistro_ml.py","$root/resources/scene/GLTF_Bistro_ML","$stage/assets/Bistro","--mobile")
    Invoke-CheckedTool python $params
  } else {
    Invoke-CheckedTool python @("$PSScriptRoot/prepare_bistro.py","$root/resources/scene/GLTF_Bistro","$stage/assets/Bistro")
  }
  if ($Dance) {
    $actorArgs=@("$PSScriptRoot/prepare_dance.py","$root/resources/animation/stormtrooper","$stage/assets/Bistro")
    if ($BistroML) { $actorArgs+="--ml" }
    Invoke-CheckedTool python $actorArgs
    Copy-Item "$Build/_deps/ozz-license.txt" "$stage/assets/Bistro/ozz-license.txt"
  }
} else {
  $src = "$root/resources/scene/Sponza"
  $dst = "$stage/assets/Sponza"
  if ($Astc) {
    $doc = Get-Content "$src/Sponza.gltf" -Raw | ConvertFrom-Json
    foreach ($buffer in $doc.buffers) {
      if ($buffer.uri -ne 'Sponza.bin') { throw "Unexpected Sponza buffer URI" }
      Copy-Item -LiteralPath "$src/Sponza.bin" -Destination $dst
    }
    foreach ($image in $doc.images) {
      if ($image.uri -notmatch '^[a-zA-Z0-9_-]+\.(jpg|png)$') { throw "Unexpected Sponza image URI" }
      $image.uri = [IO.Path]::ChangeExtension($image.uri, 'mobile.ktx2')
      $image | Add-Member -NotePropertyName mimeType -NotePropertyValue 'image/ktx2' -Force
      Copy-Item -LiteralPath "$src/$($image.uri)" -Destination $dst
    }
    [IO.File]::WriteAllText("$dst/Sponza.gltf", ($doc | ConvertTo-Json -Depth 100 -Compress))
  } else {
    Copy-Item "$src/*" -Destination $dst -Include '*.gltf','*.bin','*.jpg','*.png'
  }
}
$lighting="$stage/assets/Lighting"
Invoke-CheckedTool $BakePython @("$PSScriptRoot/bake_mobile_lighting.py","$root/resources",$lighting,$model)
[IO.File]::WriteAllText("$lighting/quality.txt",$Quality)
Copy-Item "$ndk/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" $lib
Invoke-CheckedTool "$ndk/toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-strip.exe" @('--strip-debug',"$Build/libDemoAndroid.so",'-o',"$lib/libDemoAndroid.so")
$manifest=[IO.File]::ReadAllText("$root/platforms/android/app/src/main/AndroidManifest.xml").Replace('<manifest ','<manifest package="com.vkdemo" android:versionCode="1" android:versionName="m60" ')
[IO.File]::WriteAllText("$stage/AndroidManifest.xml",$manifest)
Push-Location $stage
try {
  Invoke-CheckedTool "$tools/aapt.exe" @('package','-f','-M','AndroidManifest.xml','-I',"$Sdk/platforms/android-35/android.jar",'-A','assets','--min-sdk-version','30','--target-sdk-version','35','-F','base.apk')
  Invoke-CheckedTool "$tools/aapt.exe" @('add','base.apk','lib/arm64-v8a/libDemoAndroid.so','lib/arm64-v8a/libc++_shared.so')
  if ($ValidationLayer) {
    Copy-Item $ValidationLayer "$lib/libVkLayer_khronos_validation.so"
    Invoke-CheckedTool "$tools/aapt.exe" @('add','base.apk','lib/arm64-v8a/libVkLayer_khronos_validation.so')
  }
  Invoke-CheckedTool "$tools/zipalign.exe" @('-f','4','base.apk','aligned.apk')
  $suffix=if ($ValidationLayer) { '-validation' } else { '' }
  if ($Astc -or $BistroML) { $suffix="-ASTC$suffix" }
  if ($Dance) { $suffix="-Dance$suffix" }
  if ($BistroML) { $suffix="-BistroML512$suffix" } elseif ($SceneName -eq "Bistro") { $suffix="-Bistro512$suffix" }
  $apk="$Build/M60-$Profile-$Height$suffix-$Quality.apk"
  Invoke-CheckedTool "$tools/apksigner.bat" @('sign','--ks',"$env:USERPROFILE/.android/debug.keystore",'--ks-pass','pass:android','--out',$apk,'aligned.apk')
  Write-Host "Gradle asset argument: -PopticksAssets=$stage/assets"
  Get-FileHash $apk
} finally { Pop-Location }
