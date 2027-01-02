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
static const int kMaxHiZSamplesPerAxis = 8;
// Allow a finer mip for static opaque draws. Stop at the first
// uncovered texel so a large visible box rarely needs the full scan.
static const int kOpaqueHiZSamplesPerAxis = 18;
static const float kHiZPixelBoundaryEpsilon = 1.0e-4;
static const float kHiZClipBoundaryEpsilon = 1.0e-5;
// Screen-space error budget for derived LOD selection, in pixels.
#ifdef MGIP_TILE_DEFERRED
static const float kLodPixelErrorThreshold = 1.5;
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
#ifdef MGIP_TILE_DEFERRED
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

#ifdef MGIP_SPATIAL_BOUNDS
// The four groups enclose vertices, not triangles. All four must be outside
// the SAME plane: an edge can connect vertices in entirely different groups.
bool outsideSpatialBounds(uint4 boxes, float3 center, float3 extent, float radius)
{
    if (any(boxes == 0u)) return false;
    const float3 halfSize = max(extent, 0.001);
    const float eyeDistance = length(center - gpuCullingUniforms.cameraPositionAndMeshletInfo.xyz);
    // Allow for camera jitter and finite precision near the frustum edges.
    const float guard = 0.01 + (eyeDistance + radius) * 0.004;
    [loop]
    for (uint i = 0; i < uint(LGPUCullingFrustumPlaneCount); ++i)
    {
        const float4 plane = gpuCullingUniforms.frustumPlanes[i];
        const float d = dot(plane.xyz, center) + plane.w;
        if (d >= -guard) continue;
        const float3 scaled = plane.xyz * halfSize;
        const float4 x = float4((boxes >> (scaled.x > 0 ? 15u : 0u)) & 31u);
        const float4 y = float4((boxes >> (scaled.y > 0 ? 20u : 5u)) & 31u);
        const float4 z = float4((boxes >> (scaled.z > 0 ? 25u : 10u)) & 31u);
        const float4 support = x * scaled.x + y * scaled.y + z * scaled.z;
        const float bias = scaled.x + scaled.y + scaled.z;
        if (all(support * (2.0 / 31.0) - bias + d < -guard))
            return true;
    }
    return false;
}
#endif

#ifdef MGIP_CULL_INDEX_RANGES
// A contiguous subrange fits the same MDI command. Interior holes are kept
// so neither draw identity nor the order of the retained triangles changes.
void trimIndexRange(inout GPUCullIndirectCommand command, uint4 bounds, float3 center, float3 extent)
{
    const float3 parent = max(extent, 0.001);
    uint visible = 0u;
    [loop]
    for (uint i = 0; i < 4u; ++i)
    {
        const uint word = bounds[i];
        const uint3 shifts = uint3(0u, 5u, 10u);
        const float3 lo = float3((word.xxx >> shifts) & 31u);
        const float3 hi = float3(((word >> 15u).xxx >> shifts) & 31u);
        const float3 mid = center + ((lo + hi) / 31.0 - 1.0) * parent;
        const float3 halfSize = (hi - lo) / 31.0 * parent + parent * 0.0002 + 0.002;
        if (word == 0u || isInsideFrustum(mid, length(halfSize), halfSize))
            visible |= 1u << i;
    }
    if (visible == 0u)
    {
        command.indexCount = 0u;
        return;
    }
    const uint triangles = command.indexCount / 3u;
    const uint begin = (triangles * uint(firstbitlow(visible)) / 4u) * 3u;
    const uint end = (triangles * (uint(firstbithigh(visible)) + 1u) / 4u) * 3u;
    command.firstIndex += begin;
    command.indexCount = end - begin;
}
#endif

bool trySelectConservativeMip(int sampleLimit,
                              float2 pixelMin,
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
        if(sampleSpan.x <= sampleLimit && sampleSpan.y <= sampleLimit)
        {
            mipLevel = candidateMip;
            sampleMin = candidateMin;
            sampleMax = candidateMax;
            return true;
        }
    }

    return false;
}

#if defined(MGIP_RASTER_LOD) && defined(MGIP_TILE_DEPTH)
float4 loadHiZRow(int4 xs, int y, uint mipLevel)
{
    // One sampled view spans the chain. Mip choice is per invocation and
    // needs no non-uniform descriptor indexing or per-texel mip switch.
    return float4(depthPyramidTexture[0].Load(int3(xs.x, y, mipLevel)),
                  depthPyramidTexture[0].Load(int3(xs.y, y, mipLevel)),
                  depthPyramidTexture[0].Load(int3(xs.z, y, mipLevel)),
                  depthPyramidTexture[0].Load(int3(xs.w, y, mipLevel)));
}
#else
float loadDepthPyramidMip(uint mipLevel, int2 coord)
{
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
}

#endif

bool isHiZFootprintCovered(uint mipLevel, int2 sampleMin, int2 sampleMax, float requiredDepth)
{
#if defined(MGIP_RASTER_LOD) && defined(MGIP_TILE_DEPTH)
    // Issue independent loads before the first depth dependency. Repeat
    // only the last texel on short edges, never sample beyond the footprint.
    [loop]
    for(int y = sampleMin.y; y <= sampleMax.y; y += 2)
    {
        const int nextY = min(y + 1, sampleMax.y);
        [loop]
        for(int x = sampleMin.x; x <= sampleMax.x; x += 4)
        {
            const int4 xs = min(x + int4(0, 1, 2, 3), sampleMax.x);
            const float4 a = loadHiZRow(xs, y, mipLevel);
            const float4 b = loadHiZRow(xs, nextY, mipLevel);
            if(!(all(a > requiredDepth) && all(b > requiredDepth)))
                return false;
        }
    }
#else
    [loop]
    for(int y = sampleMin.y; y <= sampleMax.y; ++y)
    {
        [loop]
        for(int x = sampleMin.x; x <= sampleMax.x; ++x)
        {
            // A single hole suffices to keep the draw. Only reject after
            // testing every overlapped texel, including the one-pixel guard.
            if(!(loadDepthPyramidMip(mipLevel, int2(x, y)) > requiredDepth))
                return false;
        }
    }
#endif
    return true;
}

bool tryProjectConservativeBounds(float3 centerView,
                                  float3 halfExtent,
                                  bool worldAligned,
                                  out float2 minNdc,
                                  out float2 maxNdc,
                                  out float nearestDepth)
{
    minNdc = float2(1.0e30, 1.0e30);
    maxNdc = float2(-1.0e30, -1.0e30);
    nearestDepth = 0.0;

    // With clip.w positive over the entire bounding box, every x/w, y/w,
    // and z/w extremum occurs at a corner, so projecting all eight corners is a conservative bound for
    // perspective (including off-axis/wide-FOV) and orthographic matrices.
    [unroll]
    for(uint cornerIndex = 0u; cornerIndex < 8u; ++cornerIndex)
    {
        const float3 cornerSign = float3(
            (cornerIndex & 1u) != 0u ? 1.0 : -1.0,
            (cornerIndex & 2u) != 0u ? 1.0 : -1.0,
            (cornerIndex & 4u) != 0u ? 1.0 : -1.0);
        float3 offset = cornerSign * halfExtent;
        if(worldAligned)
            offset = mul((float3x3)gpuCullingUniforms.viewMatrix, offset);
        const float3 cornerView = centerView + offset;
        const float4 cornerClip =
            mul(gpuCullingUniforms.projectionMatrix, float4(cornerView, 1.0));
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

bool isOccluded(float3 center, float radius, float3 extent, bool useWorldBox, bool countObject = true)
{
    const float conservativeRadius = radius * 1.1 + 0.1;
    const float3 centerView = mul(gpuCullingUniforms.viewMatrix, float4(center, 1.0)).xyz;
    float2 minNdc;
    float2 maxNdc;
    float nearestDepth;
    float3 halfExtent = float3(conservativeRadius);
    bool worldAligned = false;
    int sampleLimit = kMaxHiZSamplesPerAxis;
#ifdef MGIP_TILE_DEFERRED
#if defined(MGIP_RASTER_LOD)
    // Rotate the actual corners instead of enclosing the rotated box in
    // another AABB. Thin walls otherwise span unrelated foreground holes.
    // Animated draws and draws without trustworthy bounds have zero extent.
    worldAligned = useWorldBox && any(extent > 0.0);
#endif
    if(worldAligned)
    {
        halfExtent = extent * 1.001 + 0.005;
        sampleLimit = kOpaqueHiZSamplesPerAxis;
    }
    else if(any(extent > 0.0))
    {
        float3 projected = mul(abs((float3x3)gpuCullingUniforms.viewMatrix), extent);
        halfExtent = min(halfExtent, projected * 1.001 + 0.005);
    }
#endif
    if(!tryProjectConservativeBounds(
           centerView, halfExtent, worldAligned, minNdc, maxNdc, nearestDepth))
    {
        if (countObject) InterlockedAdd(cullStats[0].hizRejectedNearCount, 1u);
        return false;
    }

    const float2 guardBandNdc = 2.0 / max(gpuCullingUniforms.screenSizeAndPyramidSize.xy, float2(1.0, 1.0));

    minNdc -= guardBandNdc;
    maxNdc += guardBandNdc;
    if(maxNdc.x < -1.0 || minNdc.x > 1.0 || maxNdc.y < -1.0 || minNdc.y > 1.0)
    {
        if (countObject) InterlockedAdd(cullStats[0].hizRejectedOffscreenCount, 1u);
        return false;
    }

    minNdc = clamp(minNdc, float2(-1.0, -1.0), float2(1.0, 1.0));
    maxNdc = clamp(maxNdc, float2(-1.0, -1.0), float2(1.0, 1.0));

    const float2 screenSize = gpuCullingUniforms.screenSizeAndPyramidSize.xy;
    const float2 pyramidSize = gpuCullingUniforms.screenSizeAndPyramidSize.zw;
    uint mipCount = uint(gpuCullingUniforms.cullingInfo.y);
#if defined(MGIP_RASTER_LOD) && defined(MGIP_TILE_DEPTH)
    // A mobile mip budget can cap the generated chain below the nominal size.
    uint width, height, levels;
    depthPyramidTexture[0].GetDimensions(0, width, height, levels);
    mipCount = min(mipCount, levels);
#endif

    const float2 framebufferCorner0 = demoNdcToFramebufferUv(minNdc);
    const float2 framebufferCorner1 = demoNdcToFramebufferUv(maxNdc);
    const float2 minPixel = min(framebufferCorner0, framebufferCorner1) * screenSize;
    const float2 maxPixel = max(framebufferCorner0, framebufferCorner1) * screenSize;
    uint mipLevel;
    int2 sampleMin;
    int2 sampleMax;
    if(!trySelectConservativeMip(sampleLimit,
                                 minPixel,
                                 maxPixel,
                                 screenSize,
                                 pyramidSize,
                                 mipCount,
                                 mipLevel,
                                 sampleMin,
                                 sampleMax))
    {
        if (countObject) InterlockedAdd(cullStats[0].hizRejectedLargeCount, 1u);
        return false;
    }
    if (countObject) InterlockedAdd(cullStats[0].hizTestedCount, 1u);

    float depthEpsilon = gpuCullingUniforms.cullingInfo.w;
#ifdef MGIP_TILE_DEFERRED
    // A fixed reverse-Z bias can exceed the entire depth of a distant wall.
    // Keep the one-pixel guard above and a floor for depth quantization.
    depthEpsilon = min(depthEpsilon, max(0.00001, nearestDepth * 0.005));
#endif
    return isHiZFootprintCovered(mipLevel, sampleMin, sampleMax, nearestDepth + depthEpsilon);
}

#ifdef MGIP_CUTOUT_RANGES
// Depth for these tests comes only from the existing opaque bootstrap.
// Preserve triangle order, including any hidden interval between visible ends.
void trimCutoutRange(inout GPUCullIndirectCommand command, uint3 bounds, float3 center, float3 extent)
{
    if (any((bounds & 0x80000000u) == 0u)) return;
    const float3 parent = max(extent, 0.001) * 1.0002 + 0.002;
    uint visible = 0u;
    [loop]
    for (uint step = 0; step < 3u; ++step)
    {
        // If both ends survive, the middle cannot shorten this command.
        if (visible == 5u) return;
        const uint part = step == 0u ? 0u : 3u - step;
        const uint word = bounds[part];
        const uint3 shifts = uint3(0u, 5u, 10u);
        const float3 lo = float3((word.xxx >> shifts) & 31u);
        const float3 hi = float3(((word >> 15u).xxx >> shifts) & 31u);
        const float3 mid = center + ((lo + hi) / 31.0 - 1.0) * parent;
        const float3 halfSize = (hi - lo) / 31.0 * parent + 0.002;
        const float radius = length(halfSize);
        if (!isInsideFrustum(mid, radius, halfSize)) continue;
        if (!isOccluded(mid, radius, halfSize, true, false))
            visible |= 1u << part;
    }
    if (visible == 0u)
    {
        command.indexCount = 0u;
        return;
    }
    const uint triangles = command.indexCount / 3u;
    const uint begin = triangles * uint(firstbitlow(visible)) / 3u * 3u;
    const uint end = triangles * (uint(firstbithigh(visible)) + 1u) / 3u * 3u;
    command.firstIndex += begin;
    command.indexCount = end - begin;
}
#endif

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

    InterlockedAdd(cullStats[0].totalCount, 1u);

    const GPUCullObject objectData = gpuCullObjects[objectIndex];
    const bool isTransparent = (objectData.flags & LGPUCullFlagTransparent) != 0u;
    if(isTransparent)
    {
        InterlockedAdd(cullStats[0].transparentCount, 1u);
    }
    else
    {
        InterlockedAdd(cullStats[0].opaqueCount, 1u);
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
    float radius;
    if(useMeshletCulling)
    {
        // meshlet 模式：用 meshlet 局部包围球 + 世界矩阵实时变换，忽略 objectData 中的预计算世界球
        const Meshlet meshlet = meshlets[objectIndex];
        const float4 worldSphere = transformMeshletLocalBoundsSphere(meshlet.objectIndex, meshlet.boundsSphere);
        center = worldSphere.xyz;
        radius = max(worldSphere.w, 0.0);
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

    float3 extent = float3(0.0);
#ifdef MGIP_TILE_DEFERRED
    if(!useMeshletCulling)
        extent = asfloat(uint3(objectData._lodPadding0, objectData._lodPadding1, objectData._lodPadding2));
#endif
#ifdef MGIP_GPU_SKINNING
    if ((objectData.flags & LGPUCullFlagSkinned) != 0u)
    {
        InterlockedAdd(cullStats[0]._padding1, 1u);
        center = gpuCullingUniforms.dynamicBounds.xyz;
        radius = gpuCullingUniforms.dynamicBounds.w;
        // Rest-pose extents must not clip the animated limbs. A moving character
        // is also not a suitable bootstrap occluder for the following frame.
        extent = float3(0.0);
    }
#endif
    bool beyondGrassRange = false;
#ifdef MGIP_RASTER_LOD
    if ((objectData.flags & LGPUCullFlagGrass) != 0u)
    {
        const float3 delta = center - gpuCullingUniforms.cameraPositionAndMeshletInfo.xyz;
        const float limit = gpuCullingUniforms.cameraRight.w + radius;
        beyondGrassRange = dot(delta, delta) > limit * limit;
    }
#endif
    if(beyondGrassRange || (enableFrustumCulling && !isInsideFrustum(center, radius, extent)))
    {
        InterlockedAdd(cullStats[0].frustumCulledCount, 1u);
        cullResults[objectIndex] = LGPUCullResultFrustumCulled;
        indirectCommands[objectIndex] = command;
        return;
    }

    if(isMeshletConeCulled(objectIndex, center, radius))
    {
        InterlockedAdd(cullStats[0].meshletConeCulledCount, 1u);
        cullResults[objectIndex] = LGPUCullResultConeCulled;
        indirectCommands[objectIndex] = command;
        return;
    }

    const bool useOcclusion = gpuCullingUniforms.cullingInfo.z > 0.5;
#ifndef MGIP_NO_HIZ
    if(enableOcclusionCulling && useOcclusion)
    {
        InterlockedAdd(cullStats[0].hizCandidateCount, 1u);
        const bool opaque = !isTransparent && (objectData.flags & LGPUCullFlagAlphaMask) == 0u;
        if(isOccluded(center, radius, extent, opaque))
        {
            InterlockedAdd(cullStats[0].occlusionCulledCount, 1u);
            cullResults[objectIndex] = LGPUCullResultOcclusionCulled;
            indirectCommands[objectIndex] = command;
            return;
        }
    }

#endif
    // LOD selection runs only for objects that survived every cull, so culled objects keep the
    // source range and their command stays byte-identical to the pre-LOD path.
#ifdef MGIP_CULL_INDEX_RANGES
    uint rangeLevel = 0u;
#endif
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
        // Project the same conservative support as the frustum test along
        // the view axis so large flat facades can select a valid LOD.
        const float supportZ = any(extent > 0.0)
            ? min(radius, dot(abs(gpuCullingUniforms.viewMatrix[2].xyz), extent)) : radius;
        const float lodDistance = max(viewDepth - supportZ, 1.0e-4);
#else
        const float lodDistance = viewDepth;
#endif
        int chosenLevel = -1;
        const float outputHeight = max(gpuCullingUniforms.cameraPositionAndMeshletInfo.w,
                                       gpuCullingUniforms.screenSizeAndPyramidSize.y);
        for(uint level = 0u; level < objectData.lodLevelCount; ++level)
        {
            const float projectedError = objectData.lodLevels[level].geometricError
                * 0.5 * outputHeight * projScaleY / lodDistance;
            const float threshold = (objectData.flags & LGPUCullFlagAlphaMask) != 0u
                ? 0.75 : kLodPixelErrorThreshold;
            if(projectedError <= threshold)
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
#if defined(MGIP_TILE_DEFERRED) && !defined(MGIP_GPU_SKINNING)
            // SKN1 builds reserve these counters for actor visibility.
            InterlockedAdd(cullStats[0]._padding1, 1u);
            InterlockedAdd(cullStats[0]._padding2, command.indexCount - objectData.lodLevels[uint(chosenLevel)].indexCount);
#endif
            command.indexCount = objectData.lodLevels[uint(chosenLevel)].indexCount;
            command.firstIndex = objectData.lodLevels[uint(chosenLevel)].firstIndex;
#ifdef MGIP_CULL_INDEX_RANGES
            rangeLevel = uint(chosenLevel) + 1u;
#endif
        }
        // vertexOffset and firstInstance stay untouched: every derived level reuses the source
        // vertex buffer (MeshLodBuilder only permutes indices) and the draw identity is per object.
    }

#ifdef MGIP_GPU_SKINNING
    if ((objectData.flags & LGPUCullFlagSkinned) != 0u)
        InterlockedAdd(cullStats[0]._padding2, 1u);
#endif
    command.instanceCount = 1u;
    InterlockedAdd(cullStats[0].visibleCount, 1u);
    uint compactIndex = 0u;
    if(isTransparent)
    {
        InterlockedAdd(cullStats[0].transparentVisibleCount, 1u);
        InterlockedAdd(drawCounts[0].transparentCount, 1u, compactIndex);
        compactIndex += objectCount * 3u;
    }
    else if((objectData.flags & LGPUCullFlagAlphaMask) != 0u)
    {
#ifdef MGIP_CUTOUT_RANGES
        // Only the source mesh has these three boxes. Derived LODs, grass,
        // animated meshes and stale transforms retain their original range.
        if (!useMeshletCulling && enableFrustumCulling && enableOcclusionCulling && useOcclusion &&
            command.indexCount >= 4096u * 3u && command.firstIndex == objectData.firstIndex &&
            command.indexCount == objectData.indexCount && any(extent > 0.0) &&
            (objectData.flags & LGPUCullFlagGrass) == 0u)
        {
            trimCutoutRange(command, uint3(objectData.lodLevels[0]._padding, objectData.lodLevels[1]._padding,
                                           objectData.lodLevels[2]._padding), center, extent);
        }
#endif
        InterlockedAdd(drawCounts[0].alphaTestCount, 1u, compactIndex);
        compactIndex += objectCount * 2u;
    }
    else
    {
        InterlockedAdd(cullStats[0].opaqueVisibleCount, 1u);
        InterlockedAdd(drawCounts[0].opaqueCount, 1u, compactIndex);
#if defined(MGIP_TILE_DEFERRED) && !defined(MGIP_NO_HIZ)
        // Keep the opaque counter and draw identities. Only the bootstrap stream
        // omits high-cost or small occluders. Main visibility is never inferred
        // from this heuristic, only from actual depth coverage.
        // Do not use a simplified silhouette from the previous LOD as
        // occlusion evidence. Its holes may differ from the current mesh.
        GPUCullIndirectCommand occluder = command;
#ifdef MGIP_RASTER_LOD
        occluder.firstIndex = objectData.lodLevels[0]._padding;
        occluder.indexCount = objectData.lodLevels[1]._padding;
        if(occluder.indexCount == 0u)
            occluder.instanceCount = 0u;
#else
        occluder.indexCount = objectData.indexCount;
        occluder.firstIndex = objectData.firstIndex;
        float3 area = extent.xyz * extent.yzx;
        float faceArea = 4.0 * max(area.x, max(area.y, area.z));
        float3 eye = mul(gpuCullingUniforms.viewMatrix, float4(center, 1.0)).xyz;
        float nearDistance = max(1.0, -eye.z - radius);
        if(faceArea < 0.012 * nearDistance * nearDistance ||
           occluder.indexCount > min(12288.0, faceArea * 192.0))
        {
            occluder.indexCount = 0u;
            occluder.instanceCount = 0u;
        }
#endif
        indirectCommands[4u * objectCount + compactIndex] = occluder;
#endif
#ifdef MGIP_SPATIAL_BOUNDS
        // The depth bootstrap above is also used next frame. Keep it intact.
        if (enableFrustumCulling && !useMeshletCulling && command.indexCount >= 3072u &&
            any(extent > 0.0) && (objectData.flags & LGPUCullFlagGrass) == 0u &&
            outsideSpatialBounds(objectData.spatialBounds, center, extent, radius))
            command.indexCount = 0u;
#endif
#ifdef MGIP_CULL_INDEX_RANGES
        // Never trim the bootstrap, animated geometry or unknown bounds.
        if (enableFrustumCulling && !useMeshletCulling && command.indexCount >= 384u &&
            any(extent > 0.0) && (objectData.flags & LGPUCullFlagGrass) == 0u)
            trimIndexRange(command, objectData.rangeBounds[rangeLevel], center, extent);
#endif
#ifdef MGIP_OPAQUE_PROBE
        // Apply only to opaque commands after preserving the real Hi-Z bootstrap.
        // Prefixes end on triangle boundaries and never read past the chosen LOD.
        const uint control = uint(gpuCullingUniforms.cameraUp.w);
        if (control == 26u)
            command.instanceCount = 0u;
        else if (control == 27u)
            command.indexCount = 0u;
        else if (control == 28u || control == 29u)
            command.indexCount = min(command.indexCount, control == 28u ? 3u : 24u);
        else if (control >= 30u && control <= 32u)
            command.indexCount = ((command.indexCount / 3u) * (control - 29u) / 4u) * 3u;
#endif
        compactIndex += objectCount;
    }
    InterlockedAdd(drawCounts[0].totalCount, 1u);
    cullResults[objectIndex] = LGPUCullResultVisible;
    indirectCommands[objectIndex] = command;
    indirectCommands[compactIndex] = command;
}

#if defined(MGIP_TILE_DEFERRED) && defined(MGIP_RASTER_LOD)
// One workgroup owns the compacted stream. Pack each draw's object index,
// logarithmic distance bin and within-bin rank into 16 + 5 + 11 bits.
static const uint kOpaqueBins = 32u;
static const uint kOpaqueCapacity = 2048u;
static const uint kOrderThreads = 128u;
groupshared uint binCounts[kOpaqueBins];
groupshared uint binOffsets[kOpaqueBins];
groupshared uint opaqueKeys[kOpaqueCapacity];
#ifdef MGIP_OPAQUE_MATERIAL_ORDER
// Eight counters per original distance bin. The material tag only affects
// order. It never determines a draw's vertex, index or descriptor address.
static const uint kMaterialBins = 8u;
groupshared uint materialOffsets[kOpaqueBins * kMaterialBins];
#endif

#ifdef MGIP_OPAQUE_INSTANCING
// The complete workgroup, including the distance bins, uses 30,980 bytes.
static const uint kGroupSlots = 1792u;
groupshared uint groupHeads[kGroupSlots];
groupshared uint groupCounts[kGroupSlots];
groupshared uint groupSlots[kOpaqueCapacity];
groupshared uint mapSize;

uint opaqueSlot(uint key)
{
    return binOffsets[(key >> 11u) & (kOpaqueBins - 1u)] + (key & (kOpaqueCapacity - 1u));
}

void groupOpaque(uint lane, uint count, uint base)
{
    if (lane == 0u) mapSize = 0u;
    for (uint h = lane; h < kGroupSlots; h += kOrderThreads)
    {
        groupHeads[h] = 0xffffffffu;
        groupCounts[h] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    // The nearest distance bin owns the draw. Keep each source command intact
    // until its final slot is known, including the original index/vertex bases.
    for (uint i = lane; i < count; i += kOrderThreads)
    {
        const uint key = opaqueKeys[i];
        const uint id = key >> 16u;
        const uint tag = gpuCullObjects[id].lodLevels[2]._padding;
        if (tag == 0u)
        {
            groupSlots[i] = kGroupSlots;
            continue;
        }
        const uint offset = indirectCommands[id].firstIndex - gpuCullObjects[id].firstIndex;
        const uint slot = (tag + offset * 173u) % kGroupSlots;
        groupSlots[i] = slot;
        InterlockedMin(groupHeads[slot], (key & 0xf800u) | i);
        InterlockedAdd(groupCounts[slot], 1u);
    }
    GroupMemoryBarrierWithGroupSync();

    // Reserve at most one mapping entry per visible object, even on a collision.
    for (uint h = lane; h < kGroupSlots; h += kOrderThreads)
    {
        const uint capacity = groupCounts[h];
        groupHeads[h] &= kOpaqueCapacity - 1u;
        if (capacity > 1u)
        {
            uint start;
            InterlockedAdd(mapSize, capacity, start);
            groupHeads[h] |= (5u * base + start) << 16u;
            groupCounts[h] = 1u;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint i = lane; i < count; i += kOrderThreads)
    {
        const uint key = opaqueKeys[i];
        const uint id = key >> 16u;
        const uint h = groupSlots[i];
        if (h == kGroupSlots)
        {
            indirectCommands[base + opaqueSlot(key)] = indirectCommands[id];
            continue;
        }
        const uint head = groupHeads[h];
        const uint mapping = head >> 16u;
        const uint leader = head & 65535u;
        if (mapping != 0u && leader == i) continue;
        GPUCullIndirectCommand draw = indirectCommands[id];
        if (mapping != 0u)
        {
            const uint other = opaqueKeys[leader] >> 16u;
            const GPUCullIndirectCommand first = indirectCommands[other];
            // Tags certify the complete source buffers and material. Two
            // instances may still select different slices of the LOD chain.
            if (gpuCullObjects[id].lodLevels[2]._padding == gpuCullObjects[other].lodLevels[2]._padding &&
                draw.firstIndex - gpuCullObjects[id].firstIndex == first.firstIndex - gpuCullObjects[other].firstIndex &&
                draw.indexCount == first.indexCount && draw.indexCount != 0u &&
                draw.instanceCount == 1u && first.instanceCount == 1u)
            {
                uint rank;
                InterlockedAdd(groupCounts[h], 1u, rank);
                indirectCommands[mapping + rank].firstInstance = id;
                draw.indexCount = 0u;
            }
        }
        indirectCommands[base + opaqueSlot(key)] = draw;
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint i = lane; i < count; i += kOrderThreads)
    {
        const uint h = groupSlots[i];
        if (h == kGroupSlots) continue;
        const uint head = groupHeads[h];
        if ((head & 65535u) != i || (head >> 16u) == 0u) continue;
        const uint key = opaqueKeys[i];
        GPUCullIndirectCommand draw = indirectCommands[key >> 16u];
        if (groupCounts[h] > 1u)
        {
            // Bit 30 marks a group. The lower 15 bits identify the first
            // object, and bits 15..29 address the secondary instance list.
            draw.firstInstance |= 0x40000000u | ((head >> 16u) << 15u);
            draw.instanceCount = groupCounts[h];
        }
        indirectCommands[base + opaqueSlot(key)] = draw;
    }
}
#endif

[numthreads(kOrderThreads, 1, 1)]
[shader("compute")]
void orderOpaqueMain(uint lane : SV_GroupIndex)
{
    const uint count = drawCounts[0].opaqueCount;
    const uint base = uint(gpuCullingUniforms.cullingInfo.x);
#ifdef MGIP_OPAQUE_PROBE
    // Modes 36..39 keep the same geometry. Only GBuffer reads the extra count.
    const uint control = uint(gpuCullingUniforms.cameraUp.w);
    const bool fits = count >= 2u && count <= kOpaqueCapacity && base <= 65535u &&
                      count <= base / 2u && gpuCullingUniforms.cullingControls.z <= 0.5;
    const uint split = fits && control >= 36u && control <= 39u ? control - 36u : 0u;
    if (lane == 0u && control >= 36u)
        drawCounts[1].opaqueCount = split == 0u ? count : count * 2u;
#endif
    // Retain the complete original stream for large scenes and meshlet draws.
    if(count < 2u || count > kOpaqueCapacity || base > 65535u || gpuCullingUniforms.cullingControls.z > 0.5)
        return;

#ifdef MGIP_OPAQUE_MATERIAL_ORDER
    // Reserve the top three bits of the 16-bit object ID only when all IDs
    // fit in 13 bits. Small lists retain the original single histogram.
    const bool byMaterial = gpuCullingUniforms.cameraUp.w > 0.5 && count >= 256u && base <= 8192u;
    if (byMaterial)
    {
        for (uint i = lane; i < kOpaqueBins * kMaterialBins; i += kOrderThreads)
            materialOffsets[i] = 0u;
    }
    else
#endif
    if(lane < kOpaqueBins)
        binCounts[lane] = 0u;
    GroupMemoryBarrierWithGroupSync();

    for(uint i = lane; i < count; i += kOrderThreads)
    {
        const uint id = indirectCommands[base + i].firstInstance;
        float3 center = gpuCullObjects[id].sphereCenterRadius.xyz;
#ifdef MGIP_OPAQUE_RADIUS_ORDER
        float radius = gpuCullObjects[id].sphereCenterRadius.w;
#endif
#ifdef MGIP_GPU_SKINNING
        if((gpuCullObjects[id].flags & LGPUCullFlagSkinned) != 0u)
        {
            center = gpuCullingUniforms.dynamicBounds.xyz;
#ifdef MGIP_OPAQUE_RADIUS_ORDER
            radius = gpuCullingUniforms.dynamicBounds.w;
#endif
        }
#endif
        const float3 delta = center - gpuCullingUniforms.cameraPositionAndMeshletInfo.xyz;
        float distanceSquared = max(1.0, dot(delta, delta));
#ifdef MGIP_OPAQUE_RADIUS_ORDER
        // Beyond 1 m this is the mean squared distance to the bounding sphere
        // surface. Delay broad draws without changing visibility or LOD.
        distanceSquared += radius * radius;
#elif defined(MGIP_GROUND_ORDER)
        // A camera over a large pavement slab can be close to its center
        // even when most of its pixels are behind other opaque surfaces.
        // Use its diameter as a lower bound only for the ordering key.
        const float radius = gpuCullObjects[id].sphereCenterRadius.w;
        const float3 extent = asfloat(uint3(gpuCullObjects[id]._lodPadding0,
                                           gpuCullObjects[id]._lodPadding1,
                                           gpuCullObjects[id]._lodPadding2));
        // Evaluate the bounds together so sorting does not branch per test.
        const bool ground = all(bool4(radius >= 8.0, min(extent.x, extent.z) > 0.0,
                                      extent.y >= 0.0, extent.y * 4096.0 <= radius));
#ifdef MGIP_GPU_SKINNING
        const bool belowEye = all(bool2(delta.y < -extent.y, (gpuCullObjects[id].flags & LGPUCullFlagSkinned) == 0u));
#else
        const bool belowEye = delta.y < -extent.y;
#endif
        distanceSquared = select(all(bool2(ground, belowEye)), max(distanceSquared, 4.0 * radius * radius),
                                 distanceSquared);
#endif
        const uint bin = uint(min(log2(distanceSquared) * 2.5, float(kOpaqueBins - 1u)));
        uint rank;
#ifdef MGIP_OPAQUE_MATERIAL_ORDER
        if (byMaterial)
        {
            const uint tag = gpuCullObjects[id].lodLevels[2]._padding & (kMaterialBins - 1u);
            InterlockedAdd(materialOffsets[bin * kMaterialBins + tag], 1u, rank);
            opaqueKeys[i] = (tag << 29u) | (id << 16u) | (bin << 11u) | rank;
            continue;
        }
#endif
        InterlockedAdd(binCounts[bin], 1u, rank);
        opaqueKeys[i] = (id << 16u) | (bin << 11u) | rank;
    }

    GroupMemoryBarrierWithGroupSync();
#ifdef MGIP_OPAQUE_MATERIAL_ORDER
    if (byMaterial)
    {
        if (lane < kOpaqueBins)
        {
            uint sum = 0u;
            [unroll]
            for (uint j = 0u; j < kMaterialBins; ++j)
            {
                const uint slot = lane * kMaterialBins + j;
                const uint size = materialOffsets[slot];
                materialOffsets[slot] = sum;
                sum += size;
            }
            binCounts[lane] = sum;
        }
        GroupMemoryBarrierWithGroupSync();
    }
#endif
    if(lane < kOpaqueBins)
    {
        uint offset = 0u;
        for(uint j = 0u; j < lane; ++j)
            offset += binCounts[j];
        binOffsets[lane] = offset;
    }

    // Finish every storage-buffer read before overwriting compacted slots.
    // The dense command at [id] already holds the exact chosen LOD and draw
    // identity. Alpha, transparent and bootstrap streams are disjoint.
    AllMemoryBarrierWithGroupSync();
#ifdef MGIP_OPAQUE_INSTANCING
    // The six segments must fit a 15-bit mapping index. Small lists rarely
    // recover the cost of building a second set of workgroup bins.
    if (count >= 256u && base <= 32768u / 6u)
    {
        groupOpaque(lane, count, base);
        return;
    }
#endif
    for(uint i = lane; i < count; i += kOrderThreads)
    {
        const uint key = opaqueKeys[i];
        const uint bin = (key >> 11u) & (kOpaqueBins - 1u);
        const uint rank = key & (kOpaqueCapacity - 1u);
#ifdef MGIP_OPAQUE_MATERIAL_ORDER
        if (byMaterial)
        {
            const uint local = materialOffsets[bin * kMaterialBins + (key >> 29u)];
            const uint id = (key >> 16u) & 8191u;
            indirectCommands[base + binOffsets[bin] + local + rank] = indirectCommands[id];
            continue;
        }
#endif
#ifdef MGIP_OPAQUE_PROBE
        if (split != 0u)
        {
            // Append an empty draw, bisect the list, or isolate one triangle.
            // Keep instance identity and never straddle a primitive boundary.
            GPUCullIndirectCommand first = indirectCommands[key >> 16u];
            GPUCullIndirectCommand second = first;
            if (split == 2u)
                first.indexCount = (first.indexCount / 6u) * 3u;
            else if (split == 3u)
                first.indexCount = min(first.indexCount, 3u);
            second.indexCount -= first.indexCount;
            if (second.indexCount != 0u)
                second.firstIndex += first.indexCount;
            const uint slot = base + 2u * (binOffsets[bin] + rank);
            indirectCommands[slot] = first;
            indirectCommands[slot + 1u] = second;
            continue;
        }
#endif
        indirectCommands[base + binOffsets[bin] + rank] = indirectCommands[key >> 16u];
    }
}
#endif
