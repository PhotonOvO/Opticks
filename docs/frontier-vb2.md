# Frontier visibility and Bistro comparison

The Windows D3D12 path follows the triangle filter, tile bins, visibility raster and surface resolve design in [The Forge Visibility Buffer 2](https://codeberg.org/The-Forge/The-Forge/src/commit/5abcdd969d0d883e9bf91f6926a8ea0935a0b3bc/Examples_3/Visibility_Buffer2/src/Visibility_Buffer.cpp). It uses the engine's own draw layout, materials and pass scheduler. Enable it with `pipeline=Frontier tvb2=1` in DiagnosticRaster or HybridRT. Leave it off for the hardware MDI comparison. PathTracing traces primary rays.

## Execution

* Consume the current GPU culled opaque and masked command partitions. The selected LOD, meshlet index range and vertex offset travel with each command. No CPU visible list or GPU count readback is required.
* Clear per-slot reverse depth and triangle IDs. Reject backfaces, off-screen and empty tiles in homogeneous coordinates. Store up to 256 references per 16×16 tile. Excess references rasterize directly during filtering and compete with the binned pass using the same 64-bit atomic maximum.
* Resolve the winning ID into perspective-correct attributes, explicit texture gradients, normal mapping, GBuffer and depth. Alpha testing happens before the depth competition. HybridRT uses DXR for shadows, separate sun sampling on multi-light scenes, ReSTIR for the remaining lights and NRD REBLUR. DiagnosticRaster retains CSM. Blended draws retain the existing renderer's transparency policy.
* The compute and graphics passes share the graphics queue. There is no independent async queue or compute shadow atlas in this implementation. The visibility words require SM 6.6 buffer atomics. A draw layout that exceeds the 32-bit ID budget uses hardware MDI. Verify `tvb2_active` in the output manifest. `tvb2_triangles` counts CPU-submitted HMobile triangles only.
* `cycles_lights=1` removes the finite point/spot range window for a request, matching Blender's glTF import. The default retains authored ranges. The glTF transmission factor is stored in the unused fourth component of the draw and RT instance emission vectors. D3D12 stores it in the FP16 emission target. Both ray paths approximate a thin sheet with straight-through rays. Transmission textures, varying IOR, thick refraction, dispersion and transmissive shadow rays are outside this model. Rebuild old serialized assets and scene caches from source after this format change.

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

Both engines read the generated West camera, full geometry and shared 1024-pixel texture proxies. The fixture repairs nonfinite tangents on the copy. The camera is at (-24.5, 1.65, 7), aimed at (-21, 1.15, 8.5), with a 52° vertical field of view, 960×540 output and black environment. Cycles uses four bounces without denoising. HybridRT `rt_frames` controls temporal warm-up on the first still request, with the last frame exported. It does not average the EXRs.

The comparison uses scene-linear RGB and separately measures display values after per-channel Reinhard and sRGB encoding. There is no per-image exposure adjustment, clipping of linear highlights, registration warp or crop. The right column shows 4× absolute display differences. The reference has Monte Carlo noise. Reported GPU stage times exclude visibility rasterization, uploads and presentation. Viewer `frame_ms` covers the entire request including warm-up.
