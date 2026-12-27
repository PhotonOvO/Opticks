#include "shader_io.h"

[[vk::binding(0, 0)]]
StructuredBuffer<GPUCullObject> gpuCullObjects;

[[vk::binding(1, 0)]]
RWStructuredBuffer<GPUCullIndirectCommand> indirectCommands;

[[vk::binding(2, 0)]]
RWStructuredBuffer<GPUCullStats> cullStats;

[[vk::binding(3, 0)]]
RWStructuredBuffer<uint> cullResults;

[[vk::binding(4, 0)]]
RWStructuredBuffer<GPUCullDrawCounts> drawCounts;

[[vk::binding(5, 0)]]
Texture2D<float> depthPyramidTexture[LDepthPyramidMaxMips];

[[vk::binding(6, 0)]]
ConstantBuffer<GPUCullingUniforms> gpuCullingUniforms;

[[vk::binding(7, 0)]]
StructuredBuffer<Meshlet> meshlets;

static const uint kDepthPyramidGeneratedMipCount = 5u;
#ifdef HMOBILE_APPLE_TILE
static const int kMaxHiZSamplesPerAxis = 16;
#else
static const int kMaxHiZSamplesPerAxis = 8;
#endif
static const float kHiZPixelBoundaryEpsilon = 1.0e-4;
static const float kHiZClipBoundaryEpsilon = 1.0e-5;
// Screen-space error budget for derived LOD selection, in pixels.
#ifdef MGIP_TILE_DEFERRED
static const float kLodPixelErrorThreshold = 1.0;
#else
static const float kLodPixelErrorThreshold = 4.0;
#endif
static const float kMeshletConeSimilarityRelativeTolerance = 1.0e-6;
static const float kMeshletConeSimilarityCutoffSlack = 1.0e-3;

[[vk::binding(8, 0)]]
StructuredBuffer<GPUSceneObject> sceneObjects;

bool isInsideFrustum(float3 center, float radius, float3 extent)
{
    const float conservativeRadius = radius * 1.05 + 0.05;
    for(uint planeIndex = 0; planeIndex < uint(LGPUCullingFrustumPlaneCount); ++planeIndex)
    {
        float4 plane = gpuCullingUniforms.frustumPlanes[planeIndex];
        float distanceToPlane = dot(plane.xyz, center) + plane.w;
        float support = conservativeRadius;
#if defined(MGIP_TILE_DEFERRED) || defined(HMOBILE_APPLE_TILE)
        if(any(extent > 0.0))
            support = min(support, dot(abs(plane.xyz), extent) * 1.05 + 0.05);
#endif
        if(distanceToPlane < -support)
        {
            return false;
        }
    }
    return true;
}

bool trySelectConservativeMip(float2 pixelMin,
                              float2 pixelMax,
                              float2 screenSize,
                              float2 pyramidSize,
                              uint mipCount,
                              out uint mipLevel,
                              out int2 sampleMin,
                              out int2 sampleMax)
{
    mipLevel = 0u;
    sampleMin = int2(0, 0);
    sampleMax = int2(-1, -1);

    const uint usableMipCount = min(mipCount, kDepthPyramidGeneratedMipCount);
    if(usableMipCount == 0u
       || any(screenSize <= float2(0.0, 0.0))
       || any(pyramidSize <= float2(0.0, 0.0)))
    {
        return false;
    }

    // Treat pixelMax as the exclusive edge of the projected rectangle.  The
    // guard band added by the caller already absorbs small projection errors.
    const float2 inclusiveMaxPixel =
        max(pixelMin, pixelMax - float2(kHiZPixelBoundaryEpsilon, kHiZPixelBoundaryEpsilon));

    // Pick the finest generated mip whose complete texel rectangle has a
    // bounded sampling cost. Every overlapped texel will be sampled below.
    for(uint candidateMip = 0u; candidateMip < usableMipCount; ++candidateMip)
    {
        const float sourceTexelSize = exp2(float(candidateMip + 1u));
        const int2 mipExtent = max(int2(1, 1), int2(pyramidSize) >> int(candidateMip));
        const float2 representedPixelMax =
            min(screenSize, float2(mipExtent) * sourceTexelSize);

        // Floor-sized Vulkan mips can omit a right/bottom strip when an input
        // dimension is odd. Never remap that strip onto unrelated depth.
        if(pixelMin.x < 0.0 || pixelMin.y < 0.0
           || pixelMax.x > representedPixelMax.x + kHiZPixelBoundaryEpsilon
           || pixelMax.y > representedPixelMax.y + kHiZPixelBoundaryEpsilon)
        {
            continue;
        }

        const int2 candidateMin = int2(floor(pixelMin / sourceTexelSize));
        const int2 candidateMax = int2(floor(inclusiveMaxPixel / sourceTexelSize));
        if(any(candidateMin < int2(0, 0)) || any(candidateMax >= mipExtent))
        {
            continue;
        }

        const int2 sampleSpan = candidateMax - candidateMin + int2(1, 1);
        if(sampleSpan.x <= kMaxHiZSamplesPerAxis && sampleSpan.y <= kMaxHiZSamplesPerAxis)
        {
            mipLevel = candidateMip;
            sampleMin = candidateMin;
            sampleMax = candidateMax;
            return true;
        }
    }

    return false;
}

float loadDepthPyramidMip(uint mipLevel, int2 coord)
{
#if defined(HMOBILE_APPLE_TILE) && defined(DEMO_METAL)
    // The Metal argument table contains one view per generated mip. Adjacent
    // lanes often use different levels, even within a single mesh.
    return depthPyramidTexture[mipLevel].Load(int3(coord, 0));
#else
    // Keep every descriptor-array index compile-time constant. mipLevel may
    // vary per invocation, but it only controls ordinary branches; this avoids
    // requiring sampled-image descriptor-array non-uniform indexing features.
    if(mipLevel == 0u)
    {
        return depthPyramidTexture[0].Load(int3(coord, 0));
    }
    if(mipLevel == 1u)
    {
        return depthPyramidTexture[1].Load(int3(coord, 0));
    }
    if(mipLevel == 2u)
    {
        return depthPyramidTexture[2].Load(int3(coord, 0));
    }
    if(mipLevel == 3u)
    {
        return depthPyramidTexture[3].Load(int3(coord, 0));
    }
    if(mipLevel == 4u)
    {
        return depthPyramidTexture[4].Load(int3(coord, 0));
    }

    // Only mip0..mip4 are generated by the one-dispatch pyramid pass.
    return 0.0;
#endif
}

float sampleHiZFootprintMinDepth(uint mipLevel, int2 sampleMin, int2 sampleMax)
{
    float conservativeDepth = 1.0;
    [loop]
    for(int y = sampleMin.y; y <= sampleMax.y; ++y)
    {
        [loop]
        for(int x = sampleMin.x; x <= sampleMax.x; ++x)
        {
            conservativeDepth =
                min(conservativeDepth, loadDepthPyramidMip(mipLevel, int2(x, y)));
        }
    }
    return conservativeDepth;
}

bool tryProjectConservativeBounds(float3 center,
                                  float3 halfSize,
                                  float4x4 clipFromBounds,
                                  out float2 minNdc,
                                  out float2 maxNdc,
                                  out float nearestDepth)
{
    minNdc = float2(1.0e30, 1.0e30);
    maxNdc = float2(-1.0e30, -1.0e30);
    nearestDepth = 0.0;

    // The box contains all vertices. With clip.w positive over the
    // entire box, every x/w, y/w, and z/w extremum of this convex box occurs
    // at a corner, so projecting all eight corners is a conservative bound for
    // perspective (including off-axis/wide-FOV) and orthographic matrices.
    [unroll]
    for(uint cornerIndex = 0u; cornerIndex < 8u; ++cornerIndex)
    {
        const float3 cornerSign = float3(
            (cornerIndex & 1u) != 0u ? 1.0 : -1.0,
            (cornerIndex & 2u) != 0u ? 1.0 : -1.0,
            (cornerIndex & 4u) != 0u ? 1.0 : -1.0);
        const float3 corner = center + cornerSign * halfSize;
        const float4 cornerClip =
            mul(clipFromBounds, float4(corner, 1.0));
        const float clipTolerance =
            kHiZClipBoundaryEpsilon * max(1.0, abs(cornerClip.w));

        // A box crossing the camera plane, near plane, or far plane does not
        // have one bounded screen-space projection. Keep it visible.
        if(cornerClip.w <= clipTolerance
           || cornerClip.z < -clipTolerance
           || cornerClip.z > cornerClip.w + clipTolerance)
        {
            return false;
        }

        const float3 cornerNdc = cornerClip.xyz / cornerClip.w;
        if(any(isnan(cornerNdc)) || any(isinf(cornerNdc)))
        {
            return false;
        }

        minNdc = min(minNdc, cornerNdc.xy);
        maxNdc = max(maxNdc, cornerNdc.xy);
        // Reverse-Z stores the nearest point at the largest depth. The AABB
        // maximum is an upper bound for every point in the enclosed geometry.
        nearestDepth = max(nearestDepth, saturate(cornerNdc.z));
    }

    return true;
}

enum class HiZResult { tested, nearPlane, offscreen, tooLarge };

bool isOccluded(float3 center, float radius, float3 extent, out HiZResult result)
{
    float2 minNdc;
    float2 maxNdc;
    float nearestDepth;
    bool projected;
#ifdef HMOBILE_APPLE_TILE
    // The registry supplies a world-space half extent about the sphere center.
    // Project it directly so long facades do not include unrelated sky. Keep
    // a 12 cm margin for wind (under 8 cm) plus 1% for large boxes.
    // The additional one-pixel guard below handles projection jitter.
    if(any(extent > 0.0) && all(extent >= 0.0) && !any(isinf(extent)))
    {
        projected = tryProjectConservativeBounds(center, extent * 1.01 + 0.12,
            gpuCullingUniforms.viewProjectionMatrix, minNdc, maxNdc, nearestDepth);
    }
    else
#endif
    {
        // Meshlets, skinned objects and missing bounds use the view-space sphere box.
        const float3 centerView = mul(gpuCullingUniforms.viewMatrix, float4(center, 1.0)).xyz;
        const float conservativeRadius = radius * 1.1 + 0.1;
        projected = tryProjectConservativeBounds(centerView, conservativeRadius.xxx,
            gpuCullingUniforms.projectionMatrix, minNdc, maxNdc, nearestDepth);
    }
    if(!projected)
    {
        result = HiZResult::nearPlane;
        return false;
    }

    const float2 guardBandNdc = 2.0 / max(gpuCullingUniforms.screenSizeAndPyramidSize.xy, float2(1.0, 1.0));

    minNdc -= guardBandNdc;
    maxNdc += guardBandNdc;
    if(maxNdc.x < -1.0 || minNdc.x > 1.0 || maxNdc.y < -1.0 || minNdc.y > 1.0)
    {
        result = HiZResult::offscreen;
        return false;
    }

    minNdc = clamp(minNdc, float2(-1.0, -1.0), float2(1.0, 1.0));
    maxNdc = clamp(maxNdc, float2(-1.0, -1.0), float2(1.0, 1.0));

    const float2 screenSize = gpuCullingUniforms.screenSizeAndPyramidSize.xy;
    const float2 pyramidSize = gpuCullingUniforms.screenSizeAndPyramidSize.zw;
    const uint mipCount = uint(gpuCullingUniforms.cullingInfo.y);

    const float2 framebufferCorner0 = demoNdcToFramebufferUv(minNdc);
    const float2 framebufferCorner1 = demoNdcToFramebufferUv(maxNdc);
    const float2 minPixel = min(framebufferCorner0, framebufferCorner1) * screenSize;
    const float2 maxPixel = max(framebufferCorner0, framebufferCorner1) * screenSize;
    uint mipLevel;
    int2 sampleMin;
    int2 sampleMax;
    if(!trySelectConservativeMip(minPixel,
                                 maxPixel,
                                 screenSize,
                                 pyramidSize,
                                 mipCount,
                                 mipLevel,
                                 sampleMin,
                                 sampleMax))
    {
        result = HiZResult::tooLarge;
        return false;
    }
    result = HiZResult::tested;
    const float depthEpsilon = gpuCullingUniforms.cullingInfo.w;
#ifdef HMOBILE_APPLE_TILE
    // Reverse-Z shrinks toward zero with distance. Keep the full tolerance
    // close up and bound its relative cost on distant R32 depth samples.
    const float tolerance = min(depthEpsilon, max(1.e-6, nearestDepth * .002));
    const float limit = nearestDepth + tolerance;
    // Reject clear samples, invalid depths and incomplete coverage.
    if(!(limit > 0.0))
        return false;
    // Compare four independent depth loads per iteration. Replicate the edge
    // on odd footprints so coverage and the strict reverse-Z test stay exact.
    [loop]
    for(int y = sampleMin.y; y <= sampleMax.y; y += 2)
    {
        int y1 = min(y + 1, sampleMax.y);
        [loop]
        for(int x = sampleMin.x; x <= sampleMax.x; x += 2)
        {
            int x1 = min(x + 1, sampleMax.x);
            float4 depths = float4(loadDepthPyramidMip(mipLevel, int2(x, y)),
                                   loadDepthPyramidMip(mipLevel, int2(x1, y)),
                                   loadDepthPyramidMip(mipLevel, int2(x, y1)),
                                   loadDepthPyramidMip(mipLevel, int2(x1, y1)));
            if(!all(depths > limit))
                return false;
        }
    }
    return true;
#else
    const float hizDepth = sampleHiZFootprintMinDepth(mipLevel, sampleMin, sampleMax);
    if(hizDepth <= depthEpsilon)
    {
        // Reverse-Z clear/empty depth is zero. Any empty sample means the
        // complete object footprint is not proven to be covered.
        return false;
    }

    return nearestDepth + depthEpsilon < hizDepth;
#endif
}

// 将 meshlet 局部包围球变换到世界空间：
//   worldCenter = M * localCenter（行主序矩阵点乘，w=1 含平移）
//   radiusScale = ||M3x3||_F >= ||M3x3||_2
// Frobenius 范数是任意非均匀缩放、父子旋转与 shear 下的安全上界。
float4 transformMeshletLocalBoundsSphere(uint sceneObjectIndex, float4 localSphere)
{
    const float4 row0 = sceneObjects[sceneObjectIndex].worldMatrixRows[0];
    const float4 row1 = sceneObjects[sceneObjectIndex].worldMatrixRows[1];
    const float4 row2 = sceneObjects[sceneObjectIndex].worldMatrixRows[2];

    const float4 localPos = float4(localSphere.xyz, 1.0);
    const float3 worldCenter = float3(dot(row0, localPos),
                                      dot(row1, localPos),
                                      dot(row2, localPos));

    const float frobeniusScale = sqrt(
        dot(row0.xyz, row0.xyz)
        + dot(row1.xyz, row1.xyz)
        + dot(row2.xyz, row2.xyz));

    return float4(worldCenter, max(localSphere.w * frobeniusScale, 0.0));
}

bool tryTransformMeshletConeAxis(uint objectIndex,
                                 float3 localAxis,
                                 out float3 worldAxis)
{
    worldAxis = float3(0.0, 0.0, 0.0);
    const GPUSceneObject sceneObject = sceneObjects[objectIndex];
    const float3 row0 = sceneObject.worldMatrixRows[0].xyz;
    const float3 row1 = sceneObject.worldMatrixRows[1].xyz;
    const float3 row2 = sceneObject.worldMatrixRows[2].xyz;
    if(any(isnan(row0)) || any(isinf(row0))
       || any(isnan(row1)) || any(isinf(row1))
       || any(isnan(row2)) || any(isinf(row2))
       || any(isnan(localAxis)) || any(isinf(localAxis)))
    {
        return false;
    }

    // A normal cone keeps its cutoff unchanged only under a similarity
    // transform. Reject non-uniform scale and shear instead of risking a false
    // backface cull. A small cutoff slack below covers accepted roundoff-sized
    // Gram-matrix deviations.
    const float rowLengthSq0 = dot(row0, row0);
    const float rowLengthSq1 = dot(row1, row1);
    const float rowLengthSq2 = dot(row2, row2);
    const float maxRowLengthSq = max(rowLengthSq0, max(rowLengthSq1, rowLengthSq2));
    const float minRowLengthSq = min(rowLengthSq0, min(rowLengthSq1, rowLengthSq2));
    if(isnan(maxRowLengthSq) || isinf(maxRowLengthSq) || minRowLengthSq <= 1.0e-10)
    {
        return false;
    }

    const float gramTolerance =
        maxRowLengthSq * kMeshletConeSimilarityRelativeTolerance;
    if(maxRowLengthSq - minRowLengthSq > gramTolerance
       || abs(dot(row0, row1)) > gramTolerance
       || abs(dot(row0, row2)) > gramTolerance
       || abs(dot(row1, row2)) > gramTolerance)
    {
        return false;
    }

    // Cofactor rows form determinant(A) * inverseTranspose(A). The raster
    // pipeline is fixed CCW with back-face culling and has no mirrored variant,
    // so a negative determinant changes winding parity. Conservatively disable
    // cone culling for mirrored or near-singular transforms; for a positive
    // determinant the normalized cofactor result has the inverse-transpose direction.
    const float3 cofactorRow0 = cross(row1, row2);
    const float3 cofactorRow1 = cross(row2, row0);
    const float3 cofactorRow2 = cross(row0, row1);
    const float determinant = dot(row0, cofactorRow0);
    const float determinantTolerance =
        maxRowLengthSq * sqrt(maxRowLengthSq) * 1.0e-6;
    if(isnan(determinant) || isinf(determinant)
       || determinant <= determinantTolerance)
    {
        return false;
    }

    const float3 inverseTransposeAxis =
        float3(dot(cofactorRow0, localAxis),
               dot(cofactorRow1, localAxis),
               dot(cofactorRow2, localAxis));
    const float axisLengthSq = dot(inverseTransposeAxis, inverseTransposeAxis);
    if(isnan(axisLengthSq) || isinf(axisLengthSq) || axisLengthSq <= 1.0e-10)
    {
        return false;
    }

    worldAxis = inverseTransposeAxis * rsqrt(axisLengthSq);
    return !(any(isnan(worldAxis)) || any(isinf(worldAxis)));
}

bool isMeshletConeCulled(uint meshletIndex, float3 center, float radius)
{
    if(gpuCullingUniforms.cullingControls.z <= 0.5 || gpuCullingUniforms.cullingControls.w <= 0.5)
    {
        return false;
    }

    const Meshlet meshlet = meshlets[meshletIndex];
    if(meshlet.objectIndex == 0xffffffffu)
    {
        return false;
    }

    const float3 localAxis = meshlet.coneAxisCutoff.xyz;
    const float coneCutoff = meshlet.coneAxisCutoff.w;
    if(dot(localAxis, localAxis) <= 1e-5 || coneCutoff <= -1.0 || coneCutoff >= 1.0)
    {
        return false;
    }

    float3 worldAxis;
    if(!tryTransformMeshletConeAxis(meshlet.objectIndex, localAxis, worldAxis))
    {
        return false;
    }

    const float3 cameraToCenter = center - gpuCullingUniforms.cameraPositionAndMeshletInfo.xyz;
    const float distanceToCamera = length(cameraToCenter);
    if(distanceToCamera <= max(radius * 2.0, 1e-4))
    {
        return false;
    }

    const float radiusSlack = min(0.15, radius / distanceToCamera);
    const float conservativeConeCutoff =
        min(1.0, coneCutoff + kMeshletConeSimilarityCutoffSlack);
    return dot(cameraToCenter / distanceToCamera, worldAxis)
        >= conservativeConeCutoff + radiusSlack;
}

// Active lanes at each call site share one atomic. In particular, a wave can
// contain several draw classes and holes left by different visibility tests.
#if defined(HMOBILE_APPLE_TILE) && defined(DEMO_METAL)
#define COUNT_ACTIVE(counter) do { \
    uint activeCount = WaveActiveCountBits(true); \
    if(WaveIsFirstLane()) InterlockedAdd(counter, activeCount); \
} while(false)
#define RESERVE_DRAW(field, slot) do { \
    uint activeCount = WaveActiveCountBits(true); \
    uint prefix = WavePrefixSum(1u); \
    uint base = 0u; \
    if(WaveIsFirstLane()) InterlockedAdd(drawCounts[0].field, activeCount, base); \
    slot = WaveReadLaneFirst(base) + prefix; \
} while(false)
#else
#define COUNT_ACTIVE(counter) InterlockedAdd(counter, 1u)
#define RESERVE_DRAW(field, slot) InterlockedAdd(drawCounts[0].field, 1u, slot)
#endif
#define COUNT_CULL_STAT(field) COUNT_ACTIVE(cullStats[0].field)

[numthreads(LGPUCullingThreadCount, 1, 1)]
[shader("compute")]
void gpuCullingMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint objectIndex = dispatchThreadId.x;
    const uint objectCount = uint(gpuCullingUniforms.cullingInfo.x);
    if(objectIndex >= objectCount)
    {
        return;
    }

    const bool useMeshletCulling = gpuCullingUniforms.cullingControls.z > 0.5;
    if(useMeshletCulling && meshlets[objectIndex].objectIndex == 0xffffffffu)
    {
        // Removed meshlet entries remain in the dense draw-address space until
        // a topology rebuild. Clear their raw command before any classification
        // or counter update so first-frame and recycled-buffer contents fail closed.
        GPUCullIndirectCommand tombstoneCommand;
#ifdef DEMO_D3D12
        tombstoneCommand.drawIndex = 0u;
#endif
        tombstoneCommand.indexCount = 0u;
        tombstoneCommand.instanceCount = 0u;
        tombstoneCommand.firstIndex = 0u;
        tombstoneCommand.vertexOffset = 0;
        tombstoneCommand.firstInstance = 0u;
        indirectCommands[objectIndex] = tombstoneCommand;
        // LGPUCullResultVisible is zero, so publish a non-visible diagnostic value.
        cullResults[objectIndex] = LGPUCullResultFrustumCulled;
        return;
    }

    COUNT_CULL_STAT(totalCount);

    const GPUCullObject objectData = gpuCullObjects[objectIndex];
    const bool isTransparent = (objectData.flags & LGPUCullFlagTransparent) != 0u;
    if(isTransparent)
    {
        COUNT_CULL_STAT(transparentCount);
    }
    else
    {
        COUNT_CULL_STAT(opaqueCount);
    }

    GPUCullIndirectCommand command;
#ifdef DEMO_D3D12
    command.drawIndex = objectIndex;
#endif
    command.indexCount = objectData.indexCount;
    command.instanceCount = 0u;
    command.firstIndex = objectData.firstIndex;
    command.vertexOffset = objectData.vertexOffset;
    command.firstInstance = objectIndex;

    float3 center;
    float3 extent = float3(0.0);
    float radius;
    if(useMeshletCulling)
    {
        // meshlet 模式：用 meshlet 局部包围球 + 世界矩阵实时变换，忽略 objectData 中的预计算世界球
        const Meshlet meshlet = meshlets[objectIndex];
        const float4 worldSphere = transformMeshletLocalBoundsSphere(meshlet.objectIndex, meshlet.boundsSphere);
        center = worldSphere.xyz;
        radius = max(worldSphere.w, 0.0);
#ifdef HMOBILE_APPLE_TILE
        if((meshlet._padding & 0x80000000u) != 0u)
        {
            // buildMobileMeshlets packs a local AABB around the sphere center.
            uint q = meshlet._padding;
            float3 halfSize = float3(uint3(q, q >> 10, q >> 20) & 1023u)
                            * (meshlet.boundsSphere.w / 1023.0);
            GPUSceneObject instance = sceneObjects[meshlet.objectIndex];
            extent = float3(dot(abs(instance.worldMatrixRows[0].xyz), halfSize),
                            dot(abs(instance.worldMatrixRows[1].xyz), halfSize),
                            dot(abs(instance.worldMatrixRows[2].xyz), halfSize));
            // Small clusters can move outside their rest pose in the wind.
            if((q & 0x40000000u) != 0u)
            {
                extent += 0.08;
                radius += 0.08;
            }
        }
#endif
    }
    else
    {
        // object-level 模式：保持原有行为，直接用预计算世界球
        center = objectData.sphereCenterRadius.xyz;
        radius = max(objectData.sphereCenterRadius.w, 0.0);
    }

    const bool enableFrustumCulling = (objectData.flags & LGPUCullFlagFrustumCulling) != 0u
                                      && gpuCullingUniforms.cullingControls.x > 0.5;
    const bool enableOcclusionCulling = (objectData.flags & LGPUCullFlagOcclusionCulling) != 0u
                                        && gpuCullingUniforms.cullingControls.y > 0.5;

#if defined(MGIP_TILE_DEFERRED) || defined(HMOBILE_APPLE_TILE)
    if(!useMeshletCulling)
        extent = asfloat(uint3(objectData._lodPadding0, objectData._lodPadding1, objectData._lodPadding2));
#endif
#ifdef MGIP_GPU_SKINNING
    if ((objectData.flags & LGPUCullFlagSkinned) != 0u)
    {
        COUNT_CULL_STAT(_padding1);
        center = gpuCullingUniforms.dynamicBounds.xyz;
        radius = gpuCullingUniforms.dynamicBounds.w;
        // Rest-pose extents must not clip the animated limbs. A moving character
        // is also not a suitable bootstrap occluder for the following frame.
        extent = float3(0.0);
    }
#endif
    if(enableFrustumCulling && !isInsideFrustum(center, radius, extent))
    {
        COUNT_CULL_STAT(frustumCulledCount);
        cullResults[objectIndex] = LGPUCullResultFrustumCulled;
        indirectCommands[objectIndex] = command;
        return;
    }

    if(isMeshletConeCulled(objectIndex, center, radius))
    {
        COUNT_CULL_STAT(meshletConeCulledCount);
        cullResults[objectIndex] = LGPUCullResultConeCulled;
        indirectCommands[objectIndex] = command;
        return;
    }

    const bool useOcclusion = gpuCullingUniforms.cullingInfo.z > 0.5;
#ifndef MGIP_NO_HIZ
    if(enableOcclusionCulling && useOcclusion)
    {
        COUNT_CULL_STAT(hizCandidateCount);
        HiZResult result;
        bool hidden = isOccluded(center, radius, extent, result);
#ifdef HMOBILE_APPLE_TILE
        // For expensive meshes, two smaller boxes can each be hidden even
        // when a corner of the overall screen rectangle includes the sky.
        if(!hidden && objectData.indexCount >= 3000u && any(extent > 0.0))
        {
            float longest = max(max(extent.x, extent.y), extent.z);
            float3 offset = (longest == extent.x ? float3(1,0,0)
                           : longest == extent.y ? float3(0,1,0) : float3(0,0,1)) * (longest * .5);
            float3 halfExtent = extent - offset;
            HiZResult part;
            bool firstHalfHidden = isOccluded(center - offset, radius, halfExtent, part);
            if(part == HiZResult::tested)
                result = HiZResult::tested;
            if(firstHalfHidden)
                hidden = isOccluded(center + offset, radius, halfExtent, part);
        }
#endif
        // Count each candidate once even if we tested multiple boxes.
        if(result == HiZResult::tested)
            COUNT_CULL_STAT(hizTestedCount);
        else if(result == HiZResult::nearPlane)
            COUNT_CULL_STAT(hizRejectedNearCount);
        else if(result == HiZResult::offscreen)
            COUNT_CULL_STAT(hizRejectedOffscreenCount);
        else
            COUNT_CULL_STAT(hizRejectedLargeCount);
        if(hidden)
        {
            COUNT_CULL_STAT(occlusionCulledCount);
            cullResults[objectIndex] = LGPUCullResultOcclusionCulled;
            indirectCommands[objectIndex] = command;
            return;
        }
    }

#endif
    // LOD selection runs only for objects that survived every cull, so culled objects keep the
    // source range and their command stays byte-identical to the pre-LOD path.
    if(objectData.lodLevelCount > 0u)
    {
        // Conservative pixel-error estimate: geometricError is in mesh units, the vertical FOV
        // scale is proj[1][1], and the view-space depth is used instead of the Euclidean
        // distance so wide-FOV edges are not underestimated.
        const float viewDepth = max(-mul(gpuCullingUniforms.viewMatrix, float4(center, 1.0)).z, 1.0e-4);
        const float projScaleY = abs(gpuCullingUniforms.projectionMatrix[1][1]);
        // lodLevels[0] is the first DERIVED level, which is already coarser than the source mesh.
        // When even that level exceeds the pixel budget the correct choice is the source range,
        // which the command already holds, so selection starts at "no level chosen".
#ifdef MGIP_TILE_DEFERRED
        const float lodDistance = max(viewDepth - radius, 1.0e-4);
#else
        const float lodDistance = viewDepth;
#endif
        const float displayHeight = gpuCullingUniforms.cameraPositionAndMeshletInfo.w;
        const float lodHeight = displayHeight > 0.0 ? displayHeight : gpuCullingUniforms.screenSizeAndPyramidSize.y;
        int chosenLevel = -1;
        for(uint level = 0u; level < objectData.lodLevelCount; ++level)
        {
            const float projectedError = objectData.lodLevels[level].geometricError
                * 0.5 * lodHeight * projScaleY / lodDistance;
            if(projectedError <= kLodPixelErrorThreshold)
            {
                chosenLevel = int(level);
            }
            else
            {
                break;
            }
        }
        if(chosenLevel >= 0)
        {
#ifdef MGIP_TILE_DEFERRED
            COUNT_CULL_STAT(_padding1);
            InterlockedAdd(cullStats[0]._padding2, command.indexCount - objectData.lodLevels[uint(chosenLevel)].indexCount);
#endif
            command.indexCount = objectData.lodLevels[uint(chosenLevel)].indexCount;
            command.firstIndex = objectData.lodLevels[uint(chosenLevel)].firstIndex;
        }
        // vertexOffset and firstInstance stay untouched: every derived level reuses the source
        // vertex buffer (MeshLodBuilder only permutes indices) and the draw identity is per object.
    }

#ifdef MGIP_GPU_SKINNING
    if ((objectData.flags & LGPUCullFlagSkinned) != 0u)
        COUNT_CULL_STAT(_padding2);
#endif
    command.instanceCount = 1u;
    COUNT_CULL_STAT(visibleCount);
    uint compactIndex = 0u;
    if(isTransparent)
    {
        COUNT_CULL_STAT(transparentVisibleCount);
        RESERVE_DRAW(transparentCount, compactIndex);
        compactIndex += objectCount * 3u;
    }
    else if((objectData.flags & LGPUCullFlagAlphaMask) != 0u)
    {
        RESERVE_DRAW(alphaTestCount, compactIndex);
        compactIndex += objectCount * 2u;
    }
    else
    {
        COUNT_CULL_STAT(opaqueVisibleCount);
        RESERVE_DRAW(opaqueCount, compactIndex);
#if defined(MGIP_TILE_DEFERRED) && !defined(MGIP_NO_HIZ)
        // Keep the opaque counter and draw identities. Only the bootstrap stream
        // omits high-cost or small occluders. Main visibility is never inferred
        // from this heuristic, only from actual depth coverage.
        GPUCullIndirectCommand occluder = command;
        float3 area = extent.xyz * extent.yzx;
        float faceArea = 4.0 * max(area.x, max(area.y, area.z));
        float3 eye = mul(gpuCullingUniforms.viewMatrix, float4(center, 1.0)).xyz;
        float nearDistance = max(1.0, -eye.z - radius);
        if(faceArea < 0.012 * nearDistance * nearDistance ||
           command.indexCount > min(12288.0, faceArea * 192.0))
        {
            occluder.indexCount = 0u;
            occluder.instanceCount = 0u;
        }
        indirectCommands[4u * objectCount + compactIndex] = occluder;
#endif
        compactIndex += objectCount;
    }
    COUNT_ACTIVE(drawCounts[0].totalCount);
    cullResults[objectIndex] = LGPUCullResultVisible;
    indirectCommands[objectIndex] = command;
    indirectCommands[compactIndex] = command;
}
