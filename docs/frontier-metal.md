# Frontier on Metal 4

Select **Frontier** in MGIP Live or pass `pipeline=Frontier` to MGIPViewer. Automatic renderer selection on Metal still chooses HMobile. The Windows route is described in [Frontier visibility and Bistro comparison](frontier-vb2.md).

See [the lighting and scene virtualization tests and limits](frontier-capabilities.md) for the combined configuration. The [current hardware tests](frontier-validation.md) cover fresh builds, paired captures, window presentation and sustained load.

## Build and run

Use a native Apple Silicon shell with Xcode and its Metal toolchain, Slang, DXC, Metal Shader Converter and the project's metal-cpp headers. Set the environment path to the same equirectangular KTX2 file on both machines.

```sh
export MGIP_ENVIRONMENT_PATH=/absolute/path/to/lilienstein_4k.ktx2
cmake -S . -B build-frontier -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DDEMO_ENABLE_METAL4=ON -DDEMO_ENABLE_VULKAN=OFF \
  -DBUILD_TESTING=ON -DMGIP_BLENDER_ENVIRONMENT="$MGIP_ENVIRONMENT_PATH"
cmake --build build-frontier --target MGIPViewer MGIPBlenderAddon
build-frontier/MGIPViewer scene.gltf --scene-camera pipeline=Frontier \
  frontier_mode=HybridRT tvb2=1 rt_frames=8 rt_bounces=3 pt_sky=0.3 \
  --output preview.png --hdr preview.pfm
```

Install the generated `MGIP-Live.zip` through Blender's add-on preferences. The native library must match Blender's CPU architecture. The viewer uses the first perspective camera in the scene with `--scene-camera`.

To measure a visible Metal window, replace the file outputs in the example with
`--native-present 720 --extent 960x540 scale=0.5 rt_frames=1 rt_upscale=1 rt_denoise=1 rt_view=Beauty`.
Set `MGIP_FRONTIER_DENOISER=metalfx` and add `--interpolate` for a second run with frame generation.
The native denoiser (`MTL4FXTemporalDenoisedScaler`) and the frame interpolator run separately.
At startup and on cuts the interpolator receives a history reset and the presenter uses the current frame twice.
The [presentation tests](frontier-validation.md#x03-长测与真实呈现) check moving pixels and display timestamps in separate runs.
Only the pixel-pair diagnostic sets `MGIP_FRONTIER_PAIR_CAPTURE`. It reads both drawables and waits for GPU completion, so keep it unset for timing.

| Mode | Metal path | Comparison limits |
| --- | --- | --- |
| DiagnosticRaster | GPU-driven opaque and alpha-masked VB2, cascaded shadow atlas, clustered lighting, screen effects and display transform | Static compatible casters use compute atlas tiles. Dynamic casters or unsupported cascade sizes use hardware shadows. |
| PathTracing | Shared accumulating reference integrator using Metal ray queries, texture-backed materials and primary hit AOVs | Uses traced primary rays. Keep TVB2 off. The reference output remains unfiltered. |
| HybridRT | Raster primary visibility, ReSTIR DI, traced visibility, diffuse GI, GGX reflections, optional tile compaction, temporal denoising and display transform | Uses MetalFX by default. Noise, history rejection, and filtered lobe views can differ from REBLUR. |

## Visibility and shadow atlas

The macOS and D3D12 Frontier paths share `shader.frontier_vb.slang`. Metal reads each 20-byte indexed indirect command's firstInstance field for the draw ID. D3D12 reads its 24-byte command's leading draw ID. Both consume GPU-compacted opaque and masked ranges. Metal uses a nested texture and sampler argument buffer, and a 64-bit atomic maximum for the packed reverse depth and triangle ID.

Set `tvb2=1` to enable the visibility pass and `atlas=1` for the DiagnosticRaster compute atlas. The asynchronous queue clears the camera workspace and processes shadow tiles. The graphics queue waits before reading those results. Set `MGIP_VB2_SERIAL=1` to run on graphics alone. Check `tvb2_active`, `async_visibility` and `compute_atlas` in the log. The CPU submission counter `tvb2_triangles` is zero on this path. HMobile retains its independent TVB2 implementation.

For Metal HybridRT, hardware visibility uses a separate indexed raster pass, the fixed-function depth test, the draw ID and the primitive ID. The compute path uses subpixel edge tests and a top-left tie rule for regular camera triangles. Both paths reconstruct attributes from the selected triangle, with explicit UV derivatives. Keep `MGIP_FRONTIER_LEGACY_MDI=1` for the older fragment-shaded control. `frontier_joint.py` verifies the two kinds of coverage independently and tests adjacent edges under bright lights. This change does not redirect D3D12 hardware raster.

### Visibility under scale and overdraw

Hi-Z uses the dimensions of the current scene depth attachment. Projected LOD error stays in display pixels. Hardware HybridRT and DiagnosticRaster both submit indirect commands in scene order on Metal. This makes equal-depth ties deterministic even when culling runs in parallel. DiagnosticRaster retains its fragment shader and uses the same stream for solid and masked draws, testing alpha only for a mask. A culled draw has zero instances. The forward pass still owns blended surfaces. The Metal VB2 filter reads compacted work lists and uses stable draw identities for the packed depth key. Its opaque kernel skips alpha sampling. The masked pass uses the same visibility buffer and the same cutoff as overflow rasterization.

For camera triangles with positive clip W, the coverage test snaps to 1/256 of a pixel. It uses exact signed integer edge products within range, leaving the original interpolation and depth equations in place. Triangles crossing the eye plane use homogeneous edge tests. The combined material pass can reuse unused space in its pixel buffer to increase tile capacity from 256 to at most 1,024 IDs. No additional per-tile allocation is required. `FrontierSurface` logs the ID limit and scratch bytes. Beyond this limit the producer rasterizes the extra triangles directly.

See [the visibility and residency tests](frontier-streaming.md#复跑). In the 1,073-layer test, the previous floating-point edge test leaked 46 background pixels along a shared diagonal at 96×80. The fixed-point test matched the hardware reference for all 12 depth and albedo comparisons. The odd 65×49 viewport held 808 IDs per tile with 64,728 bytes of shared scratch. Six 12-frame sequences tested coplanar draws behind a blended panel with and without occlusion. Outputs are under `out/frontier-goal/F02/ce074a1-{bins,order-bins,stable-hiz}`.

The material frame uses the geometric normal of the original triangle to orient the interpolated normal before applying a normal map. The VB2 resolve accounts for the winding change during coverage. The hardware GBuffer uses position derivatives on the primitive. Both handle mirrored instances and apply the back-face flip after tangent-space perturbation. The PT still traces its own primary rays. See the [normal and coverage diagnostics](frontier-validation.md#等深覆盖法线和暗部复测).

## Metal ray programs

The Metal compiler builds separate programs for surface work, wavefront paths, intersection queries, temporal reuse, spatial reuse and validation. The renderer creates the surface pipeline first. Wavefront work adds two programs and path reuse adds three. The cache survives changes to the render extent and sampling settings. The last five have an opaque specialization. Selection uses the entire acceleration structure's draw database, including off-screen occluders. Masks, alpha blends, transmission, layers, non-default IOR, missing geometry or layer texture feedback require the general programs. Opaque scenes can also specialize shading when all textures are resident and the scene has no emissive primitives. These programs skip virtual texture indirection, emitter sampling and material fetches on the final visibility ray. They still trace that ray and update the cache footprint. The renderer checks the live emitter list after each material edit. The surface and opaque intersection kernels remain shared across lighting changes. All created programs and their shared layouts stay alive until teardown for previously submitted work.

With `MGIP_FRONTIER_STATS=1`, inspect `FrontierKernels` and `FrontierTransport`. With wavefront and reuse on, the opaque path logs `programs=6` and `simple_opaque=1`. The `FrontierLighting` line reports `resident_no_emitters=1` only on the more restrictive path. Tagged material maps, a paged albedo or a mesh light disable it. Use `MGIP_FRONTIER_UNIFIED_KERNEL=1` for the single-program control. The D3D12 path keeps its shared entry. `FrontierProgramBuild` records CPU time spent creating each Metal library and pipeline. The timing includes any driver cache effects. Run `python3 tests/render/frontier_kernels.py "$viewer" "$run/kernels"` to compare raw HDR, all bounce counts and the reuse, cache and guiding counters. The independent reference integrator and MetalFX inputs do not use these specializations.

## Denoising

Each HybridRT view owns an [MTL4FXTemporalDenoisedScaler](https://developer.apple.com/documentation/metalfx/mtl4fxtemporaldenoisedscaler) at 1× by default. The shader assembles scene-linear HDR and writes linear diffuse and specular albedo, signed world normal, roughness and an R32F specular hit distance. MetalFX receives surface velocity and camera matrices alongside hit distance. REBLUR continues to receive normalized hit distance in its lobe signals. The encoder binds reverse-Z depth, previous-minus-current UV velocity scaled by the render dimensions, and the camera matrices. Frontier disables the standalone TAA pass. Scaled temporal reconstruction uses Halton jitter and unjittered velocity. History resets on camera cuts, projection or integrator changes, scene or light changes, invalid submissions and resize. With object motion enabled, transform and deformation updates retain screen history. A single bounded geometry revision invalidates cache cells near the previous and current bounds. Unknown or skipped revisions invalidate the whole cache. FilteredDiffuse and FilteredSpecular each denoise the selected lobe in isolation. Beauty denoises the combined radiance. Inspect the viewer's `denoiser` and `denoised` fields together for debug views.

The default build has no NRD download. If MetalFX is unavailable it uses a temporal bilateral filter. For a REBLUR comparison configure macOS with `-DMGIP_METAL_NRD=ON`. This fetches pinned NRD 4.18.0, MathLib, ShaderMake and sse2neon sources, builds the CPU scheduler and converts its diffuse/specular permutations to Metal libraries. This build uses REBLUR as its fallback. Both configurations prefer MetalFX. Set `MGIP_FRONTIER_DENOISER=metalfx` to require MetalFX, `reblur` to require the optional SDK build, or `bilateral` to test the default build's fallback. An unavailable explicit choice fails the render. Windows still uses its original NRD.dll and DXIL.

## HybridRT temporal and sampling controls

Object motion, caching and adaptive sampling default to off. Compaction defaults to on. A useful starting point on a static Sponza camera is
`rt_motion=1 rt_cache=1 rt_adaptive=1 rt_samples=3 rt_bounces=3`. Use the same settings for the MetalFX and REBLUR paths.

| Viewer argument | Effect and limits |
| --- | --- |
| `rt_motion=1` | VB2 and raster project rigid motion and evaluated vertex positions through the previous camera. HybridRT borrows the unused AO channel for two signed logarithmic 7-bit UV corrections. The velocity pass adds these to camera motion. Large displacements have reduced precision. Use `rt_view=Motion` for the surface and `rt_view=ReflectionMotion` for the virtual image. |
| `rt_cache=1` | Two generations of 131072 world records each use 16 MiB plus nomination storage. The first secondary vertex retains emission and direct lighting. Eligible rough hits may reuse deeper radiance. Direction bins, visibility tests, refresh and history are approximate. Inspect the [cache controls and limits](frontier-capabilities.md#c01c03-世界空间辐射缓存). |
| `rt_adaptive=1` | Previous log-luminance moments, reprojection validity, motion and gloss determine a separate sample count for each lobe. Two scratch/history regions add 16 bytes per pixel in total. The floor is one sample per lobe. Set `rt_samples` above one for savings. Reprojection checks world position, normal, metal and roughness. |
| `rt_compact=1` | When adaptive sampling has a ceiling above one, each lobe builds a two-ended GPU queue. Tiles reserve contiguous runs for single-sample and multi-sample pixels. Shadow, diffuse, specular and transmission work share 8 bytes per pixel plus queue counters. Without adaptive sampling, this switch controls the original reflection tile list. |
| `rt_budget_ms=30` | With adaptive rays enabled, adjust the sample ceiling using completed GPU timestamps for candidate generation, visibility, diffuse and reflection work. Zero disables feedback. The limit is soft and excludes denoising and presentation. The one-ray floor can exceed it. |
| `vb_materials=1` | Use with `tvb2=1` for material binning, compute shading and a compact HybridRT surface cache. |
| `rt_light_tree=1` | Sample direct lighting with a GPU power hierarchy. |
| `rt_reuse=GI` or `rt_reuse=PT` | Replay the diffuse path, or both lobes, with temporal and spatial reservoirs. Control reprojection, spatial combination and final verification with `rt_reuse_temporal`, `rt_reuse_spatial` and `rt_reuse_validate`. Select `rt_shift=Replay`, `Reconnect` or `Hybrid`. |
| `rt_upscale=1 scale=0.666667` | Reconstruct Beauty or a filtered lobe to the display extent. |
| `rt_resolution_ms=16` | Enable temporal reconstruction and vary the render scale according to the five measured HybridRT stages. |
| `rt_wavefront=1` | Run every sample and bounce through compacted queues with separate intersection, hit, miss and shadow passes. Independent of adaptive sampling. Set `rt_queue_capacity` between 64 and 262144. |
| `rt_guiding=1` | Train world-space hemispherical histograms on diffuse path vertices. No path reuse is required. Sampling and light MIS use the same mixture density. |
| `rt_frame_ms=16.67` | Prioritize measured graph time over the five-stage resolution budget. Feedback reduces extra rays, cache refreshes, temporal and spatial proposals, then render scale. Work outside the graph and presentation are excluded. A positive target does not guarantee that frame rate. |
| `vg_rt_px=1 vg_lod_px=2` | Select a shared raster and RT cluster cut on upload, then select raster LOD on the GPU. HybridRT constrains extra simplification to reduce self-intersections. |
| `vt_mb=64 vt_pages=1` | Limit base texture payloads and pack selected opaque base maps into static pages. The loader rejects budgets too small for pinned textures and the coarsest mip levels. |

### Moving geometry

MGIP Live submits Blender's evaluated split corners for armatures and shape keys. The worker keeps the last consumed pose so dropped UI submissions do not corrupt velocities. The first deformation of each new mesh rebuilds the ray scene to enable BLAS updates on that mesh. Later poses update the raster and ray shading buffers, bounds, emitter areas, affected BLAS and TLAS. The stationary submission clears previous-position markers. Static meshes retain compaction.

This path requires fixed corner order, indices, UVs and material assignment. Previous local positions occupy otherwise unused tangent data on Blender meshes without tangent-space normal maps. Topology changes and switching away from HybridRT after deformation trigger scene reloads. This does not introduce glTF skeleton playback in the standalone viewer.

For a moving reflected object, the shader evaluates the first specular hit at its previous position using triangle barycentrics and the last submitted instance transform. It mirrors the displacement across the primary tangent plane and projects the virtual point into the previous frame. FilteredSpecular receives this guide. Beauty uses it for metallic values above 0.7. The weight fades to surface motion between roughness 0.1 and 0.5. Curvature, moving mirrors, multiple reflections and mixed diffuse/specular pixels remain approximations. Adaptive specular history uses the previous distance for camera motion because classification precedes the current trace.

### Scheduling measurements

Run the comparison with the environment configured as above.

```sh
python3 tests/render/frontier_scheduling.py build-frontier-arm64/MGIPViewer \
  out/sponza/camera.gltf out/frontier-metal/final
```

The script records all available frame statistics with `MGIP_FRONTIER_STATS=1`, skips the first five timing samples and compares the last HDR export against a 64 spp, four-bounce PT image. The fixed-camera 960×540 MetalFX run used 24 HybridRT frames, VB2, three bounces and up to three samples per lobe, with budget feedback off. Results below are from one run. The lighting times exclude the denoiser and display transform. The ray counts exclude shadow rays.

| Configuration | Mean secondary rays/frame | Reuse per eligible query | Lighting median / p95 (ms) | Linear RGB MAE vs PT |
| --- | ---: | ---: | ---: | ---: |
| Fixed | 7.47M | — | 92.18 / 95.23 | 0.005603 |
| Cache | 6.37M | 33.4% | 93.83 / 95.80 | 0.005630 |
| Adaptive without queues | 3.53M | — | 66.61 / 70.97 | 0.005615 |
| Adaptive with queues | 3.53M | — | 53.77 / 56.12 | 0.005615 |
| All three | 3.00M | 33.8% | 53.75 / 56.87 | 0.005618 |

The queue test also compares unfiltered HDR after eight frames with the cache off. Both orders produced identical PFM files. Cache nomination uses a deterministic priority. Caching reduced ray count but showed no independent timing benefit here. This short test measures the adaptive compaction controls. Use [the P03 measurement](frontier-capabilities.md#p03-固定质量与动态预算长测) for the full wavefront, reuse, guiding and budget configuration.

An earlier cache-only experiment with the smaller cache used four bounces, three fixed samples per lobe and the same camera for 24 frames. With the cache off, on, on and off, lighting medians were 73.05, 71.63, 63.26 and 64.65 ms respectively. Secondary rays fell from 9.32M to 7.78–7.80M. The cached outputs differed from the first uncached image by about 0.00026 linear RGB MAE. The timing variation between runs exceeds the paired improvement, so leave caching opt-in.

### Blender validation

Use the paired runner for NRD-enabled builds. It captures the actual denoiser name and dispatch count for every HybridRT submission. For the default build add `--filters metalfx`. Remove `--validation` for an uninstrumented run. Each invocation needs a fresh directory.

```sh
python3 tests/render/frontier_blender.py build-frontier-arm64/MGIPNative.dylib out/blender-validated --validation
```

The factory cube test in `tools/blender/features_test.py` checks rigid translation and the next stationary submission in both visibility paths. Run these additional tests from the repository root with the environment texture configured.

```sh
for test in motion deformation reflection; do
  MTL_DEBUG_LAYER=1 MTL_SHADER_VALIDATION=1 \
    /Applications/Blender.app/Contents/MacOS/Blender -b --factory-startup --python-exit-code 1 \
    -P "tools/blender/frontier_${test}_test.py" -- "$PWD/build-frontier-arm64/MGIPNative.dylib" || exit 1
done
```

At 643×363, the motion test checks reflection parallax, switches compaction and moves the camera for 60 beauty frames. It passed with MetalFX and Metal REBLUR. Both visibility paths detected armature and shape-key motion and returned to zero when stationary, with one scene upload. At 640×360 a fixed mirror and camera isolated 15,918 reflected pixels for rigid translation and 15,909 for the same shape-key translation. The masks had 96.85% intersection over union. This checks motion coverage. Ghosting and direction accuracy on curved reflections still need visual review.

## Reproduce the comparison

Use Python with NumPy and Pillow. Choose lit scenes with perspective cameras, textured geometry and visible reflections. Keep external buffers, textures and environment assets identical. Run the same capture script on Windows with the D3D12 viewer and a separate output directory. Copy those outputs and supply `--reference` on the Mac.

```sh
python3 tests/render/frontier_preview.py build-frontier/MGIPViewer \
  camera0.gltf camera3.gltf wallcamera2.gltf --output out/metal --reference out/d3d12
```

Omit `--reference` for a local smoke test. The script checks camera matrices for HDR, hashes of the scene, external glTF buffers, images and environment, material and primitive counts, parameters, active paths and finite nonblack images. All modes compare the final display RGB. PathTracing and HybridRT also compare PFM values before the display transform, including guides in their original units. The runner sets `MGIP_STRICT_HDR=1` to fail an HDR export if a GPU RGB16F value is NaN or infinite. Older viewer builds sanitize those values before export and do not implement the strict check. The error metrics are descriptive. MetalFX and REBLUR require visual inspection around disocclusions and reflections. Use `MGIP_FRONTIER_DENOISER=reblur` with `--denoiser REBLUR_DIFFUSE_SPECULAR` for a matched filter comparison.

## Local verification

Three Sponza cameras on M3 Ultra and a camera0 variant using MASK for the two foliage materials produced 52 previews per filter at 960×540. HybridRT used 8 frames, one ray per lobe and three secondary bounces. PathTracing used 16 spp and four bounces. The table compares Metal VB2 against Metal hardware raster with MetalFX for HybridRT. The atlas measurement also includes camera visibility differences. Display RGB is normalized to [0, 1].

| Scene | HybridRT linear HDR MAE | Normal MAE | Atlas display RGB MAE |
| --- | ---: | ---: | ---: |
| camera0 | 0.00003264 | 9.42e-10 | 0.000246 |
| camera3 | 0.00003283 | 1.75e-9 | 0.000267 |
| wallcamera2 | 0.00003083 | 3.93e-7 | 0.000220 |
| frontier-masked | 0.00003317 | 9.42e-10 | 0.000306 |

Across the two Metal runs, all 88 HDR exports passed the strict check. For all four scenes the pre-denoise HDR, normal, visibility and path tracing outputs were identical between the MetalFX and REBLUR runs. The filtered HybridRT beauty images differed by 0.00669–0.00690 linear RGB MAE. This measures the filter change on one GPU.

The serial and asynchronous normal outputs matched exactly in all four runs. The three modes ran under Metal API and GPU validation. Blender's headless test exercised camera changes, resize, compaction, the compute atlas and mode switches.

The current HybridRT, VB2 visibility and resolve, GBuffer vertex and fragment, and velocity shaders compiled to SM 6.6 DXIL on macOS. The shared shader code has changed since the original Metal port. Windows runtime captures are still needed to establish cross-backend image parity.
