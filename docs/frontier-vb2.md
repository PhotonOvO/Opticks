# Frontier visibility and Bistro comparison

For the macOS preview, see [Frontier on Metal 4](frontier-metal.md).

The Windows D3D12 path follows the triangle filter, tile bins, visibility raster and surface resolve design in [The Forge Visibility Buffer 2](https://codeberg.org/The-Forge/The-Forge/src/commit/5abcdd969d0d883e9bf91f6926a8ea0935a0b3bc/Examples_3/Visibility_Buffer2/src/Visibility_Buffer.cpp). It uses the engine's own draw layout, materials and pass scheduler. Enable it with `pipeline=Frontier tvb2=1` in DiagnosticRaster or HybridRT. Leave it off for the hardware MDI comparison. PathTracing traces primary rays.

## Execution

* Consume the current GPU culled opaque and masked command partitions. The selected LOD, meshlet index range and vertex offset travel with each command. No CPU visible list or GPU count readback is required.
* Use the compacted stream for scheduling. Encode the original draw index, the mask partition and the triangle within the draw in each visibility ID. Resolve against the raw command at the draw index, which carries the same selected LOD. This makes equal-depth ties independent of the atomic append order.
* Clear per-slot reverse depth and triangle IDs. Reject backfaces, off-screen and empty tiles in homogeneous coordinates. Store up to 256 references per 16×16 tile. Excess references rasterize directly during filtering and compete with the binned pass using the same 64-bit atomic maximum.
* Resolve the winning ID into perspective-correct attributes, explicit texture gradients, normal mapping, GBuffer and depth. Alpha testing happens before the depth competition. HybridRT uses DXR for shadows, separate sun sampling on multi-light scenes, ReSTIR for the remaining lights and NRD REBLUR. With `atlas=1 tvb2=1`, DiagnosticRaster computes the four 1024² directional shadow cascades in a 2048² visibility atlas. The depth resolve writes the atlas and the individual layers consumed by the existing CSM lighting shader. Dynamic casters or incompatible extents retain the hardware cascade path. Blended draws retain the existing renderer's transparency policy.
* The dedicated compute queue clears the camera workspace and processes the shadow atlas, including two-sided caster coverage, normal bias and alpha tests. GPU queue waits order uploads, compute and graphics. Camera triangle filtering still follows current-frame culling on graphics. Frame slots own the scratch allocations and the producer command allocators. `MGIP_VB2_SERIAL=1` forces the same work onto graphics for a comparison run. Check `async_visibility` and `compute_atlas` separately. HybridRT uses ray-traced shadows, so its atlas flag is false. The visibility words require SM 6.6 buffer atomics. A draw layout that exceeds the 32-bit ID budget uses hardware MDI. Verify `tvb2_active` in the output manifest. `tvb2_triangles` counts CPU-submitted HMobile triangles.
* `cycles_lights=1` removes the finite point/spot range window for a request, matching Blender's glTF import. The default retains authored ranges. Specular-glossiness materials use sRGB specular maps and linear gloss alpha. The D3D12 draw workflow tag carries three seven-bit square-root-encoded specular factors. HybridRT reads 5:5:4 square-root-encoded F0 in the negative half of the emission alpha channel. PathTracing evaluates the factor and texture at hits. The glTF transmission factor is stored in the unused fourth component of the draw and RT instance emission vectors. D3D12 stores it in the FP16 emission target. Both ray paths approximate a thin sheet with straight-through rays. Transmission textures, varying IOR, thick refraction, dispersion and transmissive shadow rays are outside this model. Rebuild old serialized assets and scene caches from source after this format change.

## Reproduce on Windows

Use a D3D12 build with Slang and the official NRD 4.18.0 SDK configured through `MGIP_NRD_ROOT`. Run in the repo root with Blender, Pillow, numpy and OpenEXR available. Use a separate empty output directory with the original Bistro ML PNG assets and binary geometry accessible.

```powershell
cmake --build build/frontier --target MGIPViewer
$src = "H:/GitHub/MGIPV2/resources/scene/GLTF_Bistro_ML/bistro.gltf"
$d = "build/west"
python tools/blender/frontier_bistro.py $src $d
blender -b --factory-startup --python-exit-code 1 --python tools/blender/frontier_bistro.py -- $src $d 256
$viewer = "build/frontier/MGIPViewer.exe"
function Invoke-FrontierCapture($name, $options) {
    & $viewer "$d/west.gltf" --scene-camera --output "$d/$name.png" --hdr "$d/$name.exr" pipeline=Frontier @options
    if ($LASTEXITCODE) { throw "Failed capture $name" }
}
Invoke-FrontierCapture normals-hw @("frontier_mode=HybridRT","rt_view=Normal","rt_frames=3")
Invoke-FrontierCapture normals-vb2 @("frontier_mode=HybridRT","rt_view=Normal","rt_frames=3","tvb2=1")
Invoke-FrontierCapture Frontier32 @("frontier_mode=HybridRT","tvb2=1","cycles_lights=1","rt_samples=4","rt_bounces=3","rt_frames=32")
Invoke-FrontierCapture fast @("frontier_mode=HybridRT","tvb2=1","cycles_lights=1","rt_samples=1","rt_bounces=1","rt_frames=32")
Invoke-FrontierCapture PathTracing @("frontier_mode=PathTracing","pt_samples=256","pt_bounces=4","cycles_lights=1")
python tests/render/frontier_bistro.py $d
python tools/blender/frontier_compare.py "$d/cycles.exr" "$d/Frontier32.exr" "$d/fast.exr" "$d/PathTracing.exr"
```

## Single acceptance run

After building the viewer and creating the fixture as above, run the following in the same environment.

```powershell
ctest --test-dir build/frontier --output-on-failure
python tools/blender/frontier_accept.py build/frontier/MGIPViewer.exe build/west --scale 0.8 --seconds 3600
```

The runner verifies hardware versus compute shadows, hardware versus VB2 normals, serial versus asynchronous normals, both HybridRT budgets, PathTracing and the Cycles comparison before starting the soak. It records per-run logs, preview PNGs, EXRs with JSON metadata for the ray modes, the comparison sheet and `acceptance.json`. A failed check gives a nonzero exit status. A standalone run uses `--benchmark-seconds N` on a Frontier Raster or HybridRT capture with `--output`. Add `--hdr` to retain the benchmark metadata. The four-way runner is documented in [Bistro quality](frontier-bistro-quality.md). Use a fresh fixture directory when changing input assets.

Only the soak uses the chosen scale. At 0.8 the internal extent is 768×432 and the output is 960×540. The performance metric is steady-state throughput on a fixed camera. Each 120-frame block records and submits the whole headless frame, then drains the GPU. The first warm-up and final readback are outside the timing window. The acceptance threshold is 60 FPS for every block. These measurements exclude presentation and do not measure individual frame deadlines or iOS thermal behavior.

Both engines read the generated West camera, full geometry and shared 1024-pixel texture proxies. The fixture repairs nonfinite tangents on the copy. The camera is at (-24.5, 1.65, 7), aimed at (-21, 1.15, 8.5), with a 52° vertical field of view, 960×540 output and black environment. Cycles uses four bounces without denoising. HybridRT `rt_frames` controls temporal warm-up on the first still request, with the last frame exported. It does not average the EXRs.

The comparison uses scene-linear RGB and separately measures display values after per-channel Reinhard and sRGB encoding. There is no per-image exposure adjustment, clipping of linear highlights, registration warp or crop. The right column shows 4× absolute display differences. The reference has Monte Carlo noise. Reported GPU stage times exclude visibility rasterization, uploads and presentation. Viewer `frame_ms` covers the entire request including warm-up.

## Recorded Bistro West acceptance

Windows D3D12, GeForce RTX 5060 Ti, NRD 4.18.0. All seven CTest cases passed. The full GPU suite exited successfully. The fixed-camera throughput run used one ray per lobe, one secondary bounce, ReSTIR, REBLUR, VB2, asynchronous clear and Cycles light falloff with 32 warm-up frames.

| Internal extent | Duration | Frames | Mean FPS | Minimum 120-frame FPS | Blocks below 60 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 768×432 | 3600.590 s | 251880 | 69.955 | 63.536 | 0 of 2099 |
| 960×540 | 12.797 s | 720 | 56.261 | 54.781 | 6 of 6 |

The native short run missed the target. The hour-long result applies only to the 0.8 scale setting. The full-resolution still comparisons below use the 256-sample Cycles reference.

| Output | Linear RGB MAE | Display RGB MAE |
| --- | ---: | ---: |
| HybridRT 1 ray per lobe, 1 secondary bounce | 0.029239 | 0.045317 |
| HybridRT 4 rays per lobe, 3 secondary bounces | 0.030923 | 0.046116 |
| PathTracing 256 SPP | 0.028539 | 0.054281 |

The hardware and VB2 normal outputs differed by 0.000718 MAE. The serial and asynchronous VB2 normal outputs agreed exactly. The hardware and compute shadow configurations differed by 0.006657 MAE in the final RGB preview. That last check includes camera visibility differences and does not directly measure depth.
