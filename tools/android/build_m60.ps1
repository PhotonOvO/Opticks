param(
  [Parameter(Mandatory)] [string]$Build,
  [string]$Deps,
  [string]$SlangRoot,
  [ValidatePattern('^[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z][A-Za-z0-9_]*)+$')]
  [string]$Package="com.vkdemo",
  [string]$PreparedAssets,
  [string]$ValidationLayer,
  [switch]$Dance,
  [switch]$Astc,
  [switch]$BistroML,
  [switch]$BistroDusk,
  [switch]$BistroGrass,
  [switch]$TrackShadowCache,
  [switch]$DrawUniformTextures,
  [ValidateSet("Performance","Balanced","Quality")] [string]$Quality="Quality",
  [string]$BakePython="python",
  [string]$OzzSource,
  [string]$Sdk = "$env:LOCALAPPDATA\Android\Sdk",
  [string]$JavaHome = "$env:ProgramFiles\Android\Android Studio\jbr",
  [string]$NdkVersion = "28.2.13676358",
  [string]$VulkanSdk = $env:VULKAN_SDK,
  [ValidateSet("Debug","Release")] [string]$Config = "Release",
  [ValidateSet(720,900,1080)] [int]$Height=900,
  [ValidateSet("full","frustum","hiz","none","tile","tilehiz","tilehizlod","tilelod")] [string]$Profile="frustum",
  [ValidateSet("Bistro","Sponza")] [string]$SceneName="Bistro",
  [int]$Jobs=10,
  [switch]$FoldConstantGloss,
  [switch]$AlphaUniformBase,
  [switch]$EarlyTileInputs,
  [switch]$SkipFullscreenClears,
  [switch]$ShadowGatherCompare,
  [switch]$DirectPresent,
  [switch]$RotatedPresent,
  [switch]$ImmersivePlayback,
  [switch]$CompactIndices,
  [switch]$OpaqueInstancing,
  [switch]$ShareRasterGeometry,
  [switch]$GroundOrder,
  [switch]$OpaqueRadiusOrder,
  [switch]$OpaqueMaterialOrder,
  [switch]$FixedWorldMdi,
  [switch]$CutoutRanges,
  [switch]$PackGBufferDraws,
  [switch]$InlineGBufferFactors,
  [switch]$GrassBlocks,
  [switch]$SpatialBounds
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
  "-DMGIP_DRAW_UNIFORM_TEXTURES=$($DrawUniformTextures.IsPresent)",
  "-DMGIP_ALPHA_UNIFORM_BASE=$($AlphaUniformBase.IsPresent)",
  "-DMGIP_EARLY_TILE_INPUTS=$($EarlyTileInputs.IsPresent)",
  "-DMGIP_SKIP_FULLSCREEN_CLEARS=$($SkipFullscreenClears.IsPresent)",
  "-DMGIP_SHADOW_GATHER_COMPARE=$($ShadowGatherCompare.IsPresent)",
  "-DMGIP_DIRECT_PRESENT=$($DirectPresent.IsPresent)",
  "-DMGIP_ROTATED_PRESENT=$($RotatedPresent.IsPresent)",
  "-DMGIP_COMPACT_INDICES=$($CompactIndices.IsPresent)",
  "-DMGIP_OPAQUE_INSTANCING=$($OpaqueInstancing.IsPresent)",
  "-DMGIP_SHARE_RASTER_GEOMETRY=$($ShareRasterGeometry.IsPresent)",
  "-DMGIP_GROUND_ORDER=$($GroundOrder.IsPresent)",
  "-DMGIP_OPAQUE_RADIUS_ORDER=$($OpaqueRadiusOrder.IsPresent)",
  "-DMGIP_OPAQUE_MATERIAL_ORDER=$($OpaqueMaterialOrder.IsPresent)",
  "-DMGIP_FIXED_WORLD_MDI=$($FixedWorldMdi.IsPresent)",
  "-DMGIP_CUTOUT_RANGES=$($CutoutRanges.IsPresent)",
  "-DMGIP_PACK_GBUFFER_DRAWS=$($PackGBufferDraws.IsPresent -or $InlineGBufferFactors.IsPresent)",
  "-DMGIP_INLINE_GBUFFER_FACTORS=$($InlineGBufferFactors.IsPresent)",
  "-DMGIP_GRASS_BLOCKS=$($GrassBlocks.IsPresent)",
  "-DMGIP_SPATIAL_BOUNDS=$($SpatialBounds.IsPresent)",
  "-DMGIP_COMPACT_RASTER=$($Profile -ne 'full')",
  "-DMGIP_RASTER_LOD=$($Profile -in 'tilelod','tilehizlod')",
  "-DMGIP_DEPTH_PYRAMID=$($Profile -notin 'frustum','none','tile','tilelod')")
if ($BistroML -and $Profile -in 'tile','tilehiz','tilehizlod' -and !$PSBoundParameters.ContainsKey("Dance")) {
  $Dance = $true
}
$opts+="-DMGIP_GPU_SKINNING=$($Dance.IsPresent)"
if (!$PSBoundParameters.ContainsKey('TrackShadowCache')) {
  $TrackShadowCache = $BistroML -and $BistroDusk -and $Height -eq 720 -and $Profile -eq 'tilehizlod'
}
if ($TrackShadowCache -and ($SceneName -ne 'Bistro' -or $Profile -ne 'tilehizlod')) {
  throw "TrackShadowCache requires Bistro playback with tilehizlod"
}
$opts+="-DMGIP_TRACK_SHADOW_CACHE=$($TrackShadowCache.IsPresent)"
if ($BistroML -and $SceneName -ne "Bistro") { throw "BistroML requires Bistro" }
if ($FoldConstantGloss -and (!$BistroML -or $Profile -notlike 'tile*')) {
  throw "FoldConstantGloss requires BistroML and a Tile profile"
}
if ($BistroDusk -and (!$BistroML -or $Profile -notlike 'tile*')) { throw "BistroDusk requires BistroML and a Tile profile" }
if ($BistroML -and $BistroDusk -and $Profile -eq 'tilehizlod' -and !$PSBoundParameters.ContainsKey('BistroGrass')) {
  $BistroGrass = $true
}
if ($BistroGrass -and (!$BistroML -or $Profile -notin 'tilehizlod','tilelod')) { throw "BistroGrass requires BistroML and a Tile LOD profile" }
if ($Astc -and $SceneName -ne "Sponza" -and !$BistroML) { throw "Use -BistroML or -SceneName Sponza for ASTC" }
if ($Dance -and ($SceneName -ne "Bistro" -or $Profile -notin 'tile','tilehiz','tilehizlod')) {
  throw "Dance requires Bistro with tile, tilehiz or tilehizlod"
}
if ($OzzSource) { $opts+="-DFETCHCONTENT_SOURCE_DIR_OZZ=$((Resolve-Path $OzzSource).Path)" }
if ($Deps) {
  $Deps=(Resolve-Path $Deps).Path.Replace('\','/')
  foreach($lib in 'glm','meshoptimizer','tinygltf','volk','vulkanmemoryallocator') {
    $opts+="-DFETCHCONTENT_SOURCE_DIR_$($lib.ToUpperInvariant())=$Deps/$lib-src"
  }
  $slang="$Deps/Slang-windows-x86_64-2026.3.1"
  if (!(Test-Path $slang)) { $slang=$VulkanSdk }
  $opts+="-DSlang_ROOT=$slang"
}
if ($SlangRoot) { $opts+="-DSlang_ROOT=$SlangRoot" }
$model=if ($BistroML) { "GLTF_Bistro_ML/bistro" } elseif ($SceneName -eq "Bistro") { "GLTF_Bistro/bistro" } else { "Sponza/Sponza" }
if ($PreparedAssets) {
  $PreparedAssets=(Resolve-Path -LiteralPath $PreparedAssets).Path
  if (!(Test-Path "$PreparedAssets/$SceneName/$(Split-Path $model -Leaf).gltf") -or
      !(Test-Path "$PreparedAssets/Lighting/environment.ktx2") -or
      $Dance.IsPresent -ne (Test-Path "$PreparedAssets/$SceneName/actor.skin")) {
    throw "Prepared assets must match the scene and -Dance setting"
  }
} elseif (!(Test-Path "$root/resources/scene/$model.gltf")) {
  throw "Missing resources/scene/$model.gltf. Select -SceneName Sponza for Opticks_Assets. GLTF_Bistro_ML cannot replace the original Bistro workload."
}
Invoke-CheckedTool cmake $opts
Invoke-CheckedTool cmake @('--build',$Build,'--target','DemoAndroid','-j',"$Jobs")
if ($SkipFullscreenClears) {
  # Older NDK tools reject Slang's SPIR-V source language.
  $spirvTools = "$env:VULKAN_SDK/Bin"
  if (!(Test-Path "$spirvTools/spirv-dis.exe")) {
    $spirvTools = Split-Path -Parent (Get-Command spirv-dis.exe -CommandType Application).Source
  }
  Invoke-CheckedTool "python" @("$PSScriptRoot/check_m60_spirv.py",$Build,$spirvTools,$Profile)
}
$stage=Join-Path $Build ("package-"+[guid]::NewGuid().ToString('N'))
$lib="$stage/lib/arm64-v8a"
New-Item -ItemType Directory -Path $lib,"$stage/assets/$SceneName" | Out-Null
$lighting="$stage/assets/Lighting"
if ($Profile -like 'tile*') {
  Copy-Item -LiteralPath "$root/shaders/sgsr2/LICENSE" -Destination "$stage/assets/sgsr2-LICENSE.txt"
}
if ($PreparedAssets) {
  Copy-Item -LiteralPath "$PreparedAssets/$SceneName","$PreparedAssets/Lighting" -Destination "$stage/assets" -Recurse -Force
} else {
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
  Invoke-CheckedTool $BakePython @("$PSScriptRoot/bake_mobile_lighting.py","$root/resources",$lighting,$model)
}
[IO.File]::WriteAllText("$lighting/quality.txt",$Quality)
if ($BistroDusk) {
  Invoke-CheckedTool $BakePython @("$PSScriptRoot/bake_bistro_dusk.py","$stage/assets/Bistro/bistro.gltf","$lighting/bistro_dusk.ktx2")
} elseif (Test-Path -LiteralPath "$lighting/bistro_dusk.ktx2") {
  Remove-Item -LiteralPath "$lighting/bistro_dusk.ktx2"
}
if ($BistroML -and $PreparedAssets) {
  # Clear generated files only in this new staging directory.
  foreach ($item in 'bistro-grass.gltf','grass.bin','grass-patches.bin','grass-bed.ktx2','grass-tuft.ktx2') {
    if (Test-Path -LiteralPath "$stage/assets/Bistro/$item") {
      Remove-Item -LiteralPath "$stage/assets/Bistro/$item"
    }
  }
}
if ($FoldConstantGloss) {
  Invoke-CheckedTool $BakePython @("$PSScriptRoot/fold_mobile_gloss.py","$stage/assets/Bistro/bistro.gltf")
}
if ($BistroGrass) {
  Invoke-CheckedTool $BakePython @("$PSScriptRoot/prepare_bistro_grass.py","$stage/assets/Bistro/bistro.gltf")
}
Copy-Item "$ndk/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" $lib
Invoke-CheckedTool "$ndk/toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-strip.exe" @('--strip-debug',"$Build/libDemoAndroid.so",'-o',"$lib/libDemoAndroid.so")
$manifest=[IO.File]::ReadAllText("$root/platforms/android/app/src/main/AndroidManifest.xml").Replace('<manifest ','<manifest package="com.vkdemo" android:versionCode="1" android:versionName="m60" ').Replace('package="com.vkdemo"', ('package="'+$Package+'"'))
if ($ImmersivePlayback) {
  $manifest=$manifest.Replace('android:hasCode="false"','android:hasCode="true"').Replace('android.app.NativeActivity','com.opticks.playback.PlaybackActivity')
  $platformJar="$Sdk/platforms/android-35/android.jar"
  Invoke-CheckedTool "$JavaHome/bin/javac.exe" @('--release','11','-encoding','UTF-8','-cp',$platformJar,'-d',$stage,"$PSScriptRoot/PlaybackActivity.java")
  Invoke-CheckedTool "$tools/d8.bat" @('--min-api','30','--lib',$platformJar,'--output',$stage,"$stage/com/opticks/playback/PlaybackActivity.class")
}
[IO.File]::WriteAllText("$stage/AndroidManifest.xml",$manifest)
Push-Location $stage
try {
  Invoke-CheckedTool "$tools/aapt.exe" @('package','-f','-M','AndroidManifest.xml','-I',"$Sdk/platforms/android-35/android.jar",'-A','assets','--min-sdk-version','30','--target-sdk-version','35','-F','base.apk')
  Invoke-CheckedTool "$tools/aapt.exe" @('add','base.apk','lib/arm64-v8a/libDemoAndroid.so','lib/arm64-v8a/libc++_shared.so')
  if ($ImmersivePlayback) { Invoke-CheckedTool "$tools/aapt.exe" @('add','base.apk','classes.dex') }
  if ($ValidationLayer) {
    Copy-Item $ValidationLayer "$lib/libVkLayer_khronos_validation.so"
    Invoke-CheckedTool "$tools/aapt.exe" @('add','base.apk','lib/arm64-v8a/libVkLayer_khronos_validation.so')
  }
  Invoke-CheckedTool "$tools/zipalign.exe" @('-f','4','base.apk','aligned.apk')
  $suffix=if ($ValidationLayer) { '-validation' } else { '' }
  if ($FoldConstantGloss) { $suffix="-FoldGloss$suffix" }
  if ($EarlyTileInputs) { $suffix="-EarlyTile$suffix" }
  if ($SkipFullscreenClears) { $suffix="-SkipFullscreenClears$suffix" }
  if ($ShadowGatherCompare) { $suffix="-ShadowCmp$suffix" }
  if ($DirectPresent) { $suffix="-DirectPresent$suffix" }
  if ($RotatedPresent) { $suffix="-Rotated$suffix" }
  if ($ImmersivePlayback) { $suffix="-Immersive$suffix" }
  if ($OpaqueInstancing) { $suffix="-OpaqueInstancing$suffix" }
  if ($ShareRasterGeometry) { $suffix="-ShareRasterGeometry$suffix" }
  if ($GroundOrder) { $suffix="-GroundOrder$suffix" }
  if ($OpaqueRadiusOrder) { $suffix="-OpaqueRadiusOrder$suffix" }
  if ($BistroGrass) { $suffix="-Grass$suffix" }
  if ($BistroDusk) { $suffix="-Dusk$suffix" }
  if ($Astc -or $BistroML) { $suffix="-ASTC$suffix" }
  if ($Dance) { $suffix="-Dance$suffix" }
  if ($BistroML) { $suffix="-BistroML512$suffix" } elseif ($SceneName -eq "Bistro") { $suffix="-Bistro512$suffix" }
  $apk="$Build/M60-$Profile-$Height$suffix-$Quality.apk"
  Invoke-CheckedTool "$tools/apksigner.bat" @('sign','--ks',"$env:USERPROFILE/.android/debug.keystore",'--ks-pass','pass:android','--out',$apk,'aligned.apk')
  Write-Host "Gradle asset argument: -PopticksAssets=$stage/assets"
  Get-FileHash $apk
} finally { Pop-Location }
