// flax_ddgi_common.slang — Flax-style DDGI helpers (FGI-013, FGI-043, FGI-060)
// Include-only module: probe index math, state encode/decode, cascade sampling.
// Ported from Flax DDGI.hlsl behavior. Uses VKDemo Slang conventions.

#ifndef FLAX_DDGI_COMMON_SLANG
#define FLAX_DDGI_COMMON_SLANG

#include "shader_io.h"

static const uint kDDGIProbeStateInactive   = 0;
static const uint kDDGIProbeStateActivated  = 1;
static const uint kDDGIProbeStateActive     = 2;
static const uint kDDGIProbeIrradianceResolution = 6;
static const uint kDDGIProbeDistanceResolution   = 14;
static const float kDDGIProbeAttentionMin   = 0.02f;
static const float kDDGIProbeAttentionMax   = 0.98f;
static const float kDDGIProbeHighPriorityAttention = 0.75f;
static const float kDDGICascadeBlendSize    = 2.0f;
static const float kFlaxDDGIPi              = 3.14159265359f;

// RTXGI bounds the directional distance distribution to 1.5 probe-cell
// diagonals. Keeping the horizon larger than a cell diagonal is important:
// an all-miss probe must remain visible everywhere inside its interpolation
// cell.
static const float kFlaxDDGIDistanceHorizonScale = 1.5f;
static const float kFlaxDDGIMinVisibility = 0.05f;
static const float kFlaxDDGIFrontFacingMinVisibility = 0.12f;
static const uint kFlaxDDGIHighPriorityBudgetNumerator = 3u;
static const uint kFlaxDDGIHighPriorityBudgetDenominator = 4u;
static const uint kFlaxEmissiveSampleCount = 4u;
static const float kFlaxEmissiveTransportScale = 0.8f;

float flaxWindowedInverseSquare(float distanceToLight, float sourceRange)
{
    float distanceRatio = distanceToLight / max(sourceRange, 0.0001f);
    float window = pow(saturate(1.0f - pow(distanceRatio, 4.0f)), 2.0f);
    return window / max(distanceToLight * distanceToLight, 0.01f);
}

float2 flaxEmissiveSampleOffset(uint sampleIndex)
{
    return float2((sampleIndex & 1u) != 0u ? 0.5f : -0.5f,
                  (sampleIndex & 2u) != 0u ? 0.5f : -0.5f);
}

float3 flaxEmissiveSamplePosition(FlaxDDGIRadianceSource source, uint sampleIndex)
{
    float2 offset = flaxEmissiveSampleOffset(sampleIndex);
    return source.positionAndRange.xyz
         + source.shapeAxisXAndHalfWidth.xyz * (offset.x * source.shapeAxisXAndHalfWidth.w)
         + source.shapeAxisYAndHalfHeight.xyz * (offset.y * source.shapeAxisYAndHalfHeight.w);
}

float3 flaxEmissiveSampleRadiance(
    FlaxDDGIRadianceSource source, float3 worldPosition, uint sampleIndex,
    out float3 lightDirection, out float distanceToLight)
{
    float3 toLight = flaxEmissiveSamplePosition(source, sampleIndex) - worldPosition;
    distanceToLight = length(toLight);
    lightDirection = toLight / max(distanceToLight, 0.0001f);
    float emitterCosine = saturate(dot(normalize(source.directionAndCone.xyz), -lightDirection));
    float area = 4.0f * max(source.shapeAxisXAndHalfWidth.w, 0.001f)
                      * max(source.shapeAxisYAndHalfHeight.w, 0.001f);
    return source.colorAndType.rgb * (emitterCosine * area / float(kFlaxEmissiveSampleCount))
         * flaxWindowedInverseSquare(distanceToLight, source.positionAndRange.w) * kFlaxEmissiveTransportScale;
}

bool flaxPointOnEmissiveSource(
    FlaxDDGIRadianceSource source, float3 worldPosition, float tolerance)
{
    if (uint(source.colorAndType.w + 0.5f) != LFlaxRadianceSourceEmissive)
        return false;
    float3 offset = worldPosition - source.positionAndRange.xyz;
    float planeDistance = abs(dot(offset, normalize(source.directionAndCone.xyz)));
    float axisXDistance = abs(dot(offset, normalize(source.shapeAxisXAndHalfWidth.xyz)));
    float axisYDistance = abs(dot(offset, normalize(source.shapeAxisYAndHalfHeight.xyz)));
    return planeDistance <= tolerance
        && axisXDistance <= source.shapeAxisXAndHalfWidth.w + tolerance
        && axisYDistance <= source.shapeAxisYAndHalfHeight.w + tolerance;
}

float4 flaxOriginAndSpacing(FlaxDDGIData ddgi, uint cascade)
{
#ifdef FLAX_TILE_LIGHTING_GRID
    return lighting.light.ddgiFlaxOriginAndSpacing[cascade];
#else
    return ddgi.probesOriginAndSpacing[cascade];
#endif
}

int4 flaxScrollOffsets(FlaxDDGIData ddgi, uint cascade)
{
#ifdef FLAX_TILE_LIGHTING_GRID
    return lighting.light.ddgiFlaxScrollOffsets[cascade];
#else
    return ddgi.probesScrollOffsets[cascade];
#endif
}

float4 flaxBlendOrigin(FlaxDDGIData ddgi, uint cascade)
{
#ifdef FLAX_TILE_LIGHTING_GRID
    return lighting.light.ddgiFlaxBlendOrigin[cascade];
#else
    return ddgi.blendOrigin[cascade];
#endif
}

float flaxProbeDistanceLimit(FlaxDDGIData ddgi, uint cascadeIndex)
{
    float spacing = max(flaxOriginAndSpacing(ddgi, cascadeIndex).w, 0.0001f);
    float cellDiagonal = length(float3(spacing, spacing, spacing));
    return max(min(ddgi.rayMaxDistance,
                   cellDiagonal * kFlaxDDGIDistanceHorizonScale), 0.0001f);
}

float flaxProbeRayStartOffset(FlaxDDGIData ddgi, uint cascadeIndex)
{
    float spacing = max(flaxOriginAndSpacing(ddgi, cascadeIndex).w, 0.0001f);
    float voxelSize = max(ddgi.sdfBoundsMinAndVoxel.w, 0.0001f);
    // A sub-voxel offset avoids sampling the exact relocation boundary, while
    // the spacing cap prevents coarse SDFs from skipping a nearby thin wall.
    return min(voxelSize * 0.25f, spacing * 0.05f);
}

float flaxProbeSelfHitThreshold(FlaxDDGIData ddgi)
{
    return max(ddgi.sdfBoundsMinAndVoxel.w, 0.0001f);
}

uint2 flaxProbeTileInteriorTexel(uint2 tileTexel, uint interiorResolution)
{
    uint borderMax = interiorResolution + 1u;

    if (tileTexel.x == 0u)
    {
        if (tileTexel.y == 0u)
            return uint2(interiorResolution, interiorResolution);
        if (tileTexel.y == borderMax)
            return uint2(interiorResolution, 1u);
        return uint2(1u, borderMax - tileTexel.y);
    }
    if (tileTexel.x == borderMax)
    {
        if (tileTexel.y == 0u)
            return uint2(1u, interiorResolution);
        if (tileTexel.y == borderMax)
            return uint2(1u, 1u);
        return uint2(interiorResolution, borderMax - tileTexel.y);
    }
    if (tileTexel.y == 0u)
        return uint2(borderMax - tileTexel.x, 1u);
    if (tileTexel.y == borderMax)
        return uint2(borderMax - tileTexel.x, interiorResolution);
    return tileTexel;
}

float flaxDistanceHistoryWeight(
    FlaxDDGIData ddgi,
    uint cascadeIndex,
    uint probeState,
    bool historyValid,
    float currentMeanDistance,
    float historyMeanDistance)
{
    if (probeState == kDDGIProbeStateActivated || !historyValid)
        return 0.0f;

    float spacing = max(flaxOriginAndSpacing(ddgi, cascadeIndex).w, 0.0001f);
    float voxelSize = max(ddgi.sdfBoundsMinAndVoxel.w, 0.0001f);
    float historyRejectionThreshold = max(spacing * 0.25f, voxelSize * 2.0f);
    float disagreement = abs(currentMeanDistance - historyMeanDistance);
    float historyConfidence = 1.0f - smoothstep(
        historyRejectionThreshold,
        historyRejectionThreshold * 2.0f,
        disagreement);
    return saturate(ddgi.probeHistoryWeight) * historyConfidence;
}

float flaxIrradianceHistoryWeight(
    FlaxDDGIData ddgi,
    uint probeState,
    bool historyValid,
    float3 currentIrradiance,
    float3 historyIrradiance)
{
    if (probeState == kDDGIProbeStateActivated || !historyValid)
        return 0.0f;

    float signal = max(max(max(currentIrradiance.x, currentIrradiance.y),
                           currentIrradiance.z),
                       max(max(historyIrradiance.x, historyIrradiance.y),
                           historyIrradiance.z));
    float historyRejectionThreshold = max(0.02f, signal * 0.35f);
    float disagreement = max(
        max(abs(currentIrradiance.x - historyIrradiance.x),
            abs(currentIrradiance.y - historyIrradiance.y)),
        abs(currentIrradiance.z - historyIrradiance.z));
    float historyConfidence = 1.0f - smoothstep(
        historyRejectionThreshold,
        historyRejectionThreshold * 2.0f,
        disagreement);
    return saturate(ddgi.probeHistoryWeight) * historyConfidence;
}
float3 flaxSphericalFibonacci(float rayIndex, float rayCount)
{
    float phiGolden = sqrt(5.0f) * 0.5f + 0.5f;
    float fraction = frac(rayIndex * (phiGolden - 1.0f));
    float phi = 2.0f * kFlaxDDGIPi * fraction;
    float cosTheta = 1.0f - (2.0f * rayIndex + 1.0f) / rayCount;
    float sinTheta = sqrt(saturate(1.0f - cosTheta * cosTheta));
    return float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
}

float3 flaxOctahedralDecode(float2 encoded)
{
    float3 direction = float3(encoded, 1.0f - abs(encoded.x) - abs(encoded.y));
    if (direction.z < 0.0f)
    {
        float2 signs = float2(direction.x >= 0.0f ? 1.0f : -1.0f,
                              direction.y >= 0.0f ? 1.0f : -1.0f);
        direction.xy = (1.0f - abs(direction.yx)) * signs;
    }
    return normalize(direction);
}

float2 flaxOctahedralEncode(float3 direction, float minL1 = 0.0001f)
{
#ifndef FLAX_TILE_LIGHTING_GRID
    direction = normalize(direction);
#endif
    // Octahedral projection divides by L1, so a preceding L2 scale cancels.
    float l1 = abs(direction.x) + abs(direction.y) + abs(direction.z);
    float2 encoded = direction.xy / max(l1, minL1);
    if (direction.z < 0.0f)
    {
        float2 signs = float2(direction.x >= 0.0f ? 1.0f : -1.0f,
                              direction.y >= 0.0f ? 1.0f : -1.0f);
        encoded = (1.0f - abs(encoded.yx)) * signs;
    }
    return encoded;
}

// --- Probe index / coordinate math ---

uint getProbeIndex(FlaxDDGIData ddgi, uint3 probeCoords)
{
    uint probesPerPlane = ddgi.probesCounts.x * ddgi.probesCounts.z;
    return probeCoords.y * probesPerPlane + probeCoords.x + ddgi.probesCounts.x * probeCoords.z;
}

uint3 getProbeCoords(FlaxDDGIData ddgi, uint probeIndex)
{
    uint3 coords;
    uint probesPerPlane = ddgi.probesCounts.x * ddgi.probesCounts.z;
    coords.x = probeIndex % ddgi.probesCounts.x;
    coords.y = probeIndex / probesPerPlane;
    coords.z = (probeIndex / ddgi.probesCounts.x) % ddgi.probesCounts.z;
    return coords;
}
static const uint kDDGIProbeStateAnyValid = 3u;

bool getProbeUpdateSelection(
    FlaxDDGIData ddgi, RWStructuredBuffer<uint> activeProbes,
    inout uint cascadeIndex, inout uint updateSlot, out uint probeIndex, out uint requiredState)
{
    // Values outside the cascade index range encode the aligned list
    // stride in words. A shared dispatch spans the global update budget.
    // Convert its slot to the same (cascade, local slot) as InitArgs.
    uint base = 0u;
    if (cascadeIndex >= ddgi.probesCounts.w)
    {
        uint stride = cascadeIndex;
        cascadeIndex = 0u;
        [loop] while (cascadeIndex < ddgi.probesCounts.w)
        {
            uint count = activeProbes[base + 3u];
            if (updateSlot < count) break;
            updateSlot -= count;
            base += stride;
            ++cascadeIndex;
        }
        if (cascadeIndex == ddgi.probesCounts.w)
        {
            probeIndex = 0u;
            requiredState = kDDGIProbeStateInactive;
            return false;
        }
    }
    uint totalProbes = ddgi.probesCounts.x * ddgi.probesCounts.y * ddgi.probesCounts.z;
    uint activeCount = min(activeProbes[base + 0], totalProbes);
    uint priorityCount = min(activeProbes[base + 1], activeCount);
    uint regularCount = min(activeProbes[base + 2], activeCount - priorityCount);
    uint priorityListBase = 4u + 2u * totalProbes;
    uint regularListBase = priorityListBase + totalProbes;
    if (activeCount == 0u || updateSlot >= totalProbes)
    {
        probeIndex = 0u;
        requiredState = kDDGIProbeStateInactive;
        return false;
    }

    // InitArgs redistributes the global budget after all cascade active counts
    // are known. Every trace/update shader consumes the same GPU allocation.
    uint updateCount = min(activeProbes[base + 3], activeCount);
    if (updateSlot >= updateCount)
    {
        probeIndex = 0u;
        requiredState = kDDGIProbeStateInactive;
        return false;
    }

    // When the budget covers the active set, update every active probe exactly
    // once. This is the common smoke-test case and must not lose probes merely
    // because the priority list is shorter than the requested priority quota.
    if (updateCount >= activeCount)
    {
        if (updateSlot < priorityCount)
            probeIndex = activeProbes[base + priorityListBase + updateSlot];
        else
            probeIndex = activeProbes[base + regularListBase + (updateSlot - priorityCount)];
        requiredState = kDDGIProbeStateAnyValid;
        return probeIndex < totalProbes;
    }

    // Under a constrained budget, reserve most work for geometry-priority
    // probes, then fill any unused priority slots with regular probes. Both
    // lists are compact, so inactive logical-grid cells cannot waste dispatch
    // slots and priority/regular probes cannot race on the same atlas tile.
    uint prioritySlots = min(updateCount,
        (updateCount * kFlaxDDGIHighPriorityBudgetNumerator
         + kFlaxDDGIHighPriorityBudgetDenominator - 1u)
        / kFlaxDDGIHighPriorityBudgetDenominator);
    // On the hardware path only cells without valid history are priority.
    // Finish those before refreshing already lit cells.
    if (ddgi.radianceSourceParams.y != 0u) prioritySlots = updateCount;
    prioritySlots = min(prioritySlots, priorityCount);
    uint regularSlots = min(regularCount, updateCount - prioritySlots);
    prioritySlots += min(priorityCount - prioritySlots,
                         updateCount - prioritySlots - regularSlots);
    if (updateSlot < prioritySlots)
    {
        uint priorityOffset = ddgi.updateParams[cascadeIndex].z;
        // Logical order is Y, Z, X. During a cold start take a centered
        // slice of the shrinking list so the camera-height slab lights first.
        // Keep the rotating offset for smaller scroll updates.
        if (ddgi.radianceSourceParams.y != 0u && priorityCount > totalProbes / 2u)
            priorityOffset = (priorityCount - prioritySlots) / 2u;
        uint prioritySlot = priorityCount == 0u ? 0u
            : (priorityOffset + updateSlot) % priorityCount;
        probeIndex = activeProbes[base + priorityListBase + prioritySlot];
        requiredState = kDDGIProbeStateAnyValid;
        return probeIndex < totalProbes;
    }

    if (regularSlots == 0u || regularCount == 0u)
    {
        probeIndex = 0u;
        requiredState = kDDGIProbeStateInactive;
        return false;
    }
    uint regularSlot = updateSlot - prioritySlots;
    if (regularSlot >= regularSlots)
    {
        probeIndex = 0u;
        requiredState = kDDGIProbeStateInactive;
        return false;
    }
    uint regularOffset = ddgi.updateParams[cascadeIndex].x;
    probeIndex = activeProbes[base + regularListBase + ((regularOffset + regularSlot) % regularCount)];
    requiredState = kDDGIProbeStateAnyValid;
    return probeIndex < totalProbes;
}

bool probeMatchesUpdateState(float4 probeData, uint requiredState)
{
    uint state = decodeProbeState(probeData);
    return requiredState == kDDGIProbeStateAnyValid
        ? state != kDDGIProbeStateInactive : state == requiredState;
}


uint2 getProbeTexelCoords(FlaxDDGIData ddgi, uint cascadeIndex, uint probeIndex)
{
    uint probesPerPlane = ddgi.probesCounts.x * ddgi.probesCounts.z;
    uint planeIndex = probeIndex / probesPerPlane;
    uint gridSpaceX = probeIndex % ddgi.probesCounts.x;
    uint gridSpaceY = probeIndex / ddgi.probesCounts.x;
    return uint2(
        gridSpaceX + planeIndex * ddgi.probesCounts.x,
        gridSpaceY % ddgi.probesCounts.z + uint(cascadeIndex) * ddgi.probesCounts.z);
}

uint getScrollingProbeIndex(FlaxDDGIData ddgi, uint cascadeIndex, uint3 probeCoords)
{
    int3 offset = int3(ddgi.probesCounts.xyz) + flaxScrollOffsets(ddgi, cascadeIndex).xyz;
    uint3 scrolled = (probeCoords + uint3(offset)) % ddgi.probesCounts.xyz;
    return getProbeIndex(ddgi, scrolled);
}

// ProbeData packs physical (scrolled) coordinates as
// X = probeX + probeY * countX, Y = cascade * countZ + probeZ.
// Fallback coordinates are stored in logical grid space, so undo scrolling.
uint3 getLogicalProbeCoordsFromDataTexel(
    FlaxDDGIData ddgi, uint cascadeIndex, uint2 texelCoord)
{
    int3 counts = int3(ddgi.probesCounts.xyz);
    int3 scrolledCoords = int3(
        texelCoord.x % ddgi.probesCounts.x,
        texelCoord.x / ddgi.probesCounts.x,
        texelCoord.y % ddgi.probesCounts.z);
    int3 logicalCoords = (scrolledCoords - flaxScrollOffsets(ddgi, cascadeIndex).xyz) % counts;
    logicalCoords = (logicalCoords + counts) % counts;
    return uint3(logicalCoords);
}

float3 getProbeWorldPosition(FlaxDDGIData ddgi, uint cascadeIndex, uint3 probeCoords)
{
    float3 origin = flaxOriginAndSpacing(ddgi, cascadeIndex).xyz;
    float spacing = flaxOriginAndSpacing(ddgi, cascadeIndex).w;
    float3 gridOffset = spacing * float3(ddgi.probesCounts.xyz - 1) * 0.5f;
    return origin + float3(probeCoords) * spacing - gridOffset;
}

// --- Probe state encode / decode (matches Flax) ---

float4 encodeProbeData(float3 offset, uint state, float attention)
{
    float a = saturate(attention) * 2.0f - 1.0f;
    if (state == kDDGIProbeStateInactive)  a = -1.0f;
    if (state == kDDGIProbeStateActivated) a =  1.0f;
    return float4(offset, a);
}

float decodeProbeAttention(float4 probeData)
{
    if (probeData.w <= -1.0f) return 0.0f;
    if (probeData.w >=  1.0f) return 1.0f;
    return probeData.w * 0.5f + 0.5f;
}

uint decodeProbeState(float4 probeData)
{
    if (probeData.w <= -1.0f) return kDDGIProbeStateInactive;
    if (probeData.w >=  1.0f) return kDDGIProbeStateActivated;
    return kDDGIProbeStateActive;
}

float3 decodeProbePosition(FlaxDDGIData ddgi, float4 probeData, uint cascadeIndex, uint3 probeCoords)
{
    float3 pos = probeData.xyz * flaxOriginAndSpacing(ddgi, cascadeIndex).w;
    return pos + getProbeWorldPosition(ddgi, cascadeIndex, probeCoords);
}

// Fallback coords encoding (maps integer coords into [0,~1] float range)
float3 encodeFallbackCoords(uint3 coords)
{
    return (float3(coords) + 1.0f) / 128.0f;
}

uint3 decodeFallbackCoords(float3 data)
{
    return uint3(data * 128.0f - 1.0f);
}

bool fallbackCoordsValid(FlaxDDGIData ddgi, float3 data)
{
    if (any(data <= float3(0,0,0)))
        return false;
    uint3 coords = decodeFallbackCoords(data);
    return all(coords < ddgi.probesCounts.xyz);
}

// --- Texture UV helpers ---

float2 probeUVFromTexel(FlaxDDGIData ddgi, uint2 coords,
                   float2 octahedralCoords, uint resolution)
{
    float probeTexelSize = float(resolution + 2);
    float2 textureSize = float2(
        ddgi.probesCounts.x * ddgi.probesCounts.y * probeTexelSize,
        ddgi.probesCounts.z * ddgi.probesCounts.w * probeTexelSize);
    float2 uv = float2(coords.x, coords.y) * probeTexelSize + probeTexelSize * 0.5f;
    uv += octahedralCoords * float2(resolution * 0.5f);
    return uv / textureSize;
}

float2 getProbeUV(FlaxDDGIData ddgi, uint cascadeIndex, uint probeIndex,
                   float2 octahedralCoords, uint resolution)
{
    return probeUVFromTexel(ddgi, getProbeTexelCoords(ddgi, cascadeIndex, probeIndex),
                            octahedralCoords, resolution);
}

#ifdef HMOBILE_APPLE_TILE
// FlaxDDGIResources publishes scroll offsets in [0, counts). Each endpoint
// therefore needs at most one wrap, even when the logical cell is clamped.
uint3 wrapProbeCorner(uint3 p, uint3 counts)
{
    return p - uint3(p >= counts) * counts;
}
#endif

// --- Cascade sampling (FGI-060) ---

// Sample DDGI irradiance for a single cascade with trilinear blending.
// worldPosition: position to shade
// worldNormal: surface normal for bias
// biasedWorldPosition = worldPosition + worldNormal * normalBias
float3 sampleFlaxDDGIIrradianceCascade(
    FlaxDDGIData ddgi,
    DEMO_BINDLESS_SAMPLER2D probesData,
    DEMO_BINDLESS_SAMPLER2D probesDistance,
    DEMO_BINDLESS_SAMPLER2D probesIrradiance,
    float3 worldPosition,
    float3 worldNormal,
    uint cascadeIndex,
    float probesSpacing,
    float3 biasedWorldPosition,
    bool showVisibility)
{
    // Clamp cascade index
    if (cascadeIndex >= ddgi.probesCounts.w)
        cascadeIndex = ddgi.probesCounts.w - 1;

    uint3 probeCountsEnd = ddgi.probesCounts.xyz - 1;

    // Get base probe coordinates from biased position
    float3 probesOrigin = flaxOriginAndSpacing(ddgi, cascadeIndex).xyz;
    float3 probesExtent = probesSpacing * float3(ddgi.probesCounts.xyz - 1) * 0.5f;

    uint3 baseProbeCoords = uint3(clamp(
        (biasedWorldPosition - probesOrigin + probesExtent) / probesSpacing,
        float3(0,0,0), float3(probeCountsEnd)));

    float3 baseProbeWorldPos = getProbeWorldPosition(ddgi, cascadeIndex, baseProbeCoords);
    float3 biasAlpha = saturate((biasedWorldPosition - baseProbeWorldPos) / probesSpacing);

    // Trilinear interpolation over 8 nearest probes
    float3 irradiance = float3(0,0,0);
    float totalWeight = 0.0f;
    float visibleWeight = 0.0f;
    float validTrilinearWeight = 0.0f;
    float inactiveTrilinearWeight = 0.0f;
    float2 surfaceNormalOct = flaxOctahedralEncode(worldNormal);
#ifdef HMOBILE_APPLE_TILE
    // The eight corners share two physical addresses per axis. Avoid
    // flattening and dividing a linear probe index in the inner loop.
    uint3 scroll = uint3(flaxScrollOffsets(ddgi, cascadeIndex).xyz);
    uint3 lo = wrapProbeCorner(baseProbeCoords + scroll, ddgi.probesCounts.xyz);
    uint3 hi = wrapProbeCorner(min(baseProbeCoords + 1u, probeCountsEnd) + scroll, ddgi.probesCounts.xyz);
    uint3 atlasStride = uint3(1u, ddgi.probesCounts.x, 1u);
    lo *= atlasStride;
    hi *= atlasStride;
#endif

#ifdef FLAX_TILE_LIGHTING_GRID
    // The distance atlas already stores normalized moments. Work in cell
    // coordinates and scale the distance once, leaving the variance normalized.
    float3 cellPosition = (biasedWorldPosition - baseProbeWorldPos) / probesSpacing;
    float invLimit = rcp(flaxProbeDistanceLimit(ddgi, cascadeIndex));
    float cellToAtlas = probesSpacing * invLimit;
    float varianceFloor = 1.0e-6f * max(1.0f, invLimit * invLimit);
    float2 invAtlas = rcp(float2(ddgi.probesCounts.x * ddgi.probesCounts.y,
                                ddgi.probesCounts.z * ddgi.probesCounts.w));
    float2 irrOffset = 0.5f + surfaceNormalOct * (0.5f * kDDGIProbeIrradianceResolution /
                                                (kDDGIProbeIrradianceResolution + 2));
    // Split the cell along its main diagonal. Adjacent tetrahedra agree on
    // their shared face. Equal coordinates give the skipped corner zero weight.
    float largest = max(max(biasAlpha.x, biasAlpha.y), biasAlpha.z);
    float smallest = min(min(biasAlpha.x, biasAlpha.y), biasAlpha.z);
    float middle = max(min(biasAlpha.x, biasAlpha.y), min(max(biasAlpha.x, biasAlpha.y), biasAlpha.z));
    float4 weights = float4(1.0 - largest, largest - middle, middle - smallest, smallest);
#if defined(HMOBILE_CINEMATIC) && defined(HMOBILE_APPLE_TILE)
    [ForceUnroll]
#endif
    for (uint i = 0; i < 4; i++)
    {
        float threshold = i == 1u ? largest : middle;
        uint3 offset = i == 0u ? uint3(0) : (i == 3u ? uint3(1) : uint3(biasAlpha >= threshold));
        float weight = weights[i];
#else
    for (uint i = 0; i < 8; i++)
    {
        uint3 offset = uint3(i, i >> 1, i >> 2) & 1;
        float3 w = float3(1,1,1) - abs(float3(offset) - biasAlpha);
        float weight = w.x * w.y * w.z;
#endif
        uint3 probeCoords = clamp(baseProbeCoords + offset, uint3(0,0,0), probeCountsEnd);
#ifdef HMOBILE_APPLE_TILE
        uint3 address = uint3(offset.x != 0u ? hi.x : lo.x,
                              offset.y != 0u ? hi.y : lo.y,
                              offset.z != 0u ? hi.z : lo.z);
        uint2 texelCoord = uint2(address.x + address.y, address.z + cascadeIndex * ddgi.probesCounts.z);
#else
        uint probeIndex = getScrollingProbeIndex(ddgi, cascadeIndex, probeCoords);
        uint2 texelCoord = getProbeTexelCoords(ddgi, cascadeIndex, probeIndex);
#endif

        // Load probe data
        float4 probeData = combinedTextureLoad(probesData, int3(texelCoord, 0));

#ifdef FLAX_TILE_LIGHTING_GRID
        float2 irrUV = (float2(texelCoord) + irrOffset) * invAtlas;
#else
        float2 irrUV = probeUVFromTexel(ddgi, texelCoord, surfaceNormalOct,
                                  kDDGIProbeIrradianceResolution);
#endif
        float4 encodedIrradiance = probesIrradiance.SampleLevel(irrUV, 0);

        // Activated/inactive probes have no directional payload. Defer fallback
        // handling until the valid cage has been renormalized; otherwise an
        // inactive probe contributes weight=1 while a visible probe contributes
        // weight*visibility and the fallback can incorrectly dominate corners.
#if defined(HMOBILE_CINEMATIC) && defined(FLAX_TILE_LIGHTING_GRID)
        // Keep the four corners on one path so atlas fetches can overlap.
        // A recycled cell has zero weight even while its old data is resident.
        // Both endpoints are state sentinels. Only the open interval
        // contributes, where attention is the affine decode.
        float ready = lighting.light.ddgiFlaxRadianceSourceParams.y != 0u
            ? smoothstep(kDDGIProbeAttentionMin, kDDGIProbeAttentionMax, probeData.w * .5f + .5f)
            : 1.0f;
        ready = (abs(probeData.w) < 1.0f && encodedIrradiance.a > 0.0f) ? ready : 0.0f;
        inactiveTrilinearWeight += weight * (1.0f - ready);
        weight *= ready;
#else
        if (decodeProbeState(probeData) != kDDGIProbeStateActive || encodedIrradiance.a <= 0.0f)
        {
            inactiveTrilinearWeight += weight;
            continue;
        }
#endif
        validTrilinearWeight += weight;
        // The update pass stores a cosine-weighted radiance average. Its
        // hemispherical irradiance integral is pi times that average; using
        // 2*pi doubles all valid probe energy.
        float3 encoded = max(encodedIrradiance.rgb, float3(0,0,0));
        float3 irrSample;
#ifdef HMOBILE_APPLE_TILE
        // Default probe encoding. Keep the general decoder for custom gamma.
        if (ddgi.irradianceGamma == 5.0f)
        {
            float3 squared = encoded * encoded;
            irrSample = squared * squared * encoded * kFlaxDDGIPi;
        }
        else
#endif
            irrSample = pow(encoded, ddgi.irradianceGamma) * kFlaxDDGIPi;

        // Decode real probe position and compute visibility
#ifdef FLAX_TILE_LIGHTING_GRID
        // Preserve clamping at the last probe and the original 0.1 mm guard.
        float3 pointToProbe = float3(probeCoords - baseProbeCoords) + probeData.xyz - cellPosition;
        float distSq = dot(pointToProbe, pointToProbe);
        float distToProbe = sqrt(distSq) * cellToAtlas;
        float minDist = 0.0001f / probesSpacing;
        float3 pointToProbeDir = pointToProbe * rsqrt(max(distSq, minDist * minDist));
#else
        float3 probeWorldPos = decodeProbePosition(ddgi, probeData, cascadeIndex, probeCoords);
        float3 pointToProbe = probeWorldPos - biasedWorldPosition;
        float distToProbe = length(pointToProbe);
        float3 pointToProbeDir = pointToProbe / max(distToProbe, 0.0001f);
#endif
#if defined(HMOBILE_CINEMATIC) && defined(FLAX_TILE_LIGHTING_GRID)
        // The L2 scale cancels in the projection. Only offsets shorter
        // than minDist need a scaled guard at the probe centre.
        float2 probeToPointOct = flaxOctahedralEncode(-pointToProbe, 0.0001f * minDist);
#else
        float2 probeToPointOct = flaxOctahedralEncode(-pointToProbeDir);
#endif

        // Tight wrap floor prevents sunlit probes on the far side of an arch
        // or thin wall from bleeding warm radiance through solid geometry.
        float normalAlignment = dot(pointToProbeDir, worldNormal);
        float wrapShading = saturate((normalAlignment + 1.0f) * 0.5f);
        float backFaceWeight = wrapShading * wrapShading + 0.04f;

        // The distance atlas stores normalized raw moments (E[d], E[d^2]),
        // not variance. Raw moments can be blended temporally without losing
        // the between-frame mean-shift term.
#ifdef FLAX_TILE_LIGHTING_GRID
        float2 distanceOffset = 0.5f + probeToPointOct * (0.5f * kDDGIProbeDistanceResolution /
                                                         (kDDGIProbeDistanceResolution + 2));
        float2 probeUV = (float2(texelCoord) + distanceOffset) * invAtlas;
        float2 distanceMoments = probesDistance.SampleLevel(probeUV, 0).xy;
        float meanDistance = saturate(distanceMoments.x);
        float secondMoment = max(distanceMoments.y, 0.0f);
#else
        float2 probeUV = probeUVFromTexel(ddgi, texelCoord,
                                     probeToPointOct, kDDGIProbeDistanceResolution);
        float2 distanceMoments = probesDistance.SampleLevel(probeUV, 0).xy;
        float distanceLimit = flaxProbeDistanceLimit(ddgi, cascadeIndex);
        float meanDistance = saturate(distanceMoments.x) * distanceLimit;
        float secondMoment = max(distanceMoments.y, 0.0f)
                           * distanceLimit * distanceLimit;
        float varianceFloor = max(distanceLimit * distanceLimit * 1.0e-6f,
                                  1.0e-6f);
#endif
        float variance = max(secondMoment - meanDistance * meanDistance,
                             varianceFloor);
        float visibilityDelta = max(distToProbe - meanDistance, 0.0f);
        float rawChebyshevWeight = variance /
            (variance + visibilityDelta * visibilityDelta);
        float conservativeVisibility = rawChebyshevWeight * rawChebyshevWeight
                                     * rawChebyshevWeight;
        // A probe in front of the surface cannot be hidden by that same
        // surface. Directional moment filtering near a concave edge can still
        // mix in an adjacent wall and report a false blocker, so relax only the
        // front-facing side while keeping the conservative cubic response for
        // back-facing probes where leak prevention matters.
        float frontFacing = saturate(normalAlignment);
        float chebyshevWeight = lerp(
            conservativeVisibility, rawChebyshevWeight, frontFacing);
        float minimumVisibility = lerp(
            kFlaxDDGIMinVisibility,
            kFlaxDDGIFrontFacingMinVisibility,
            frontFacing);
        float distVis = distToProbe <= meanDistance
            ? 1.0f : max(chebyshevWeight, minimumVisibility);

        if (showVisibility) visibleWeight += weight * distVis;

        // Keep the interpolation continuous. Cubing low weights makes one
        // probe abruptly become the winner at cell boundaries.
        float contribWeight = weight * backFaceWeight * distVis;
#if defined(HMOBILE_CINEMATIC) && defined(FLAX_TILE_LIGHTING_GRID)
        contribWeight = contribWeight > 1.0e-8f ? contribWeight : 0.0f;
        irrSample = contribWeight > 0.0f ? irrSample : float3(0);
#else
        if (contribWeight <= 1.0e-8f)
            continue;
#endif
        irradiance += irrSample * contribWeight;
        totalWeight += contribWeight;
    }

    if (showVisibility) return float3(visibleWeight);
    if (totalWeight > 1.0e-8f)
    {
        // Missing probes use the average modulation of the valid cage so their
        // fallback share is measured on the same scale as backface/visibility
        // weighted probe contributions.
        float averageContributionScale =
            totalWeight / max(validTrilinearWeight, 1.0e-8f);
        float fallbackWeight = inactiveTrilinearWeight * averageContributionScale;
        irradiance += ddgi.fallbackIrradiance.rgb * fallbackWeight;
        totalWeight += fallbackWeight;
        irradiance /= totalWeight;
    }
    else
        irradiance = ddgi.fallbackIrradiance.rgb;

    return irradiance;
}

// Main entry: sample cascaded DDGI irradiance with cascade blending
float3 sampleFlaxDDGIIrradiance(
    FlaxDDGIData ddgi,
    DEMO_BINDLESS_SAMPLER2D probesData,
    DEMO_BINDLESS_SAMPLER2D probesDistance,
    DEMO_BINDLESS_SAMPLER2D probesIrradiance,
    float3 worldPosition,
    float3 worldNormal,
    float3 worldToCameraDirection,
    float normalBias,
    float viewBias,
    float cascadeBlendDistance,
    uint debugView = 0u,
    int feedbackCascade = -1)
{
    float3 result = float3(0,0,0);
    float remainingWeight = 1.0f;

    float3 safeNormal = length(worldNormal) > 0.0001f
        ? normalize(worldNormal) : float3(0, 1, 0);
    float3 safeViewDirection = length(worldToCameraDirection) > 0.0001f
        ? normalize(worldToCameraDirection) : safeNormal;
    float3 biasedPos = worldPosition
        + safeNormal * normalBias
        + safeViewDirection * viewBias;

    // Trace and atlas updates run from fine to coarse and update both
    // parities in place. Only the current and coarser levels still contain
    // last frame's data when tracing a given level.
    uint firstCascade = uint(max(feedbackCascade, 0));
#if defined(HMOBILE_CINEMATIC) && defined(FLAX_TILE_LIGHTING_GRID)
    // The published grids share a continuous blend origin and double
    // spacing at each level. Count missed boxes without a divergent search.
    // Keep the actual samples on their independently snapped grids below.
    float3 delta = abs(biasedPos - flaxBlendOrigin(ddgi, 0u).xyz);
    float3 baseExtent = flaxOriginAndSpacing(ddgi, 0u).w * float3(ddgi.probesCounts.xyz - 1u) * .5f;
    uint skip = uint(any(delta > baseExtent)) + uint(any(delta > baseExtent * 2.f))
              + uint(any(delta > baseExtent * 4.f)) + uint(any(delta > baseExtent * 8.f));
    firstCascade = max(firstCascade, skip);
#endif
    for (uint c = firstCascade; c < ddgi.probesCounts.w; c++)
    {
        float spacing = flaxOriginAndSpacing(ddgi, c).w;
        // Coverage and cross-cascade blending follow the continuous camera
        // origin. Probe lookup below remains anchored to the snapped grid.
        float3 blendOrigin = flaxBlendOrigin(ddgi, c).xyz;
        float3 extent = spacing * float3(ddgi.probesCounts.xyz - 1) * 0.5f;
        float3 edgeDistances = extent - abs(biasedPos - blendOrigin);
        if (any(edgeDistances < float3(0,0,0)))
            continue;

        float edgeDistance = min(min(edgeDistances.x, edgeDistances.y), edgeDistances.z);
        bool isLastCascade = c + 1u == ddgi.probesCounts.w;
        float blendWidth = max(cascadeBlendDistance * spacing, spacing);
        float cascadeWeight = isLastCascade
            ? remainingWeight : remainingWeight * saturate(edgeDistance / blendWidth);
        if (cascadeWeight <= 1.0e-6f)
            continue;

        if (debugView == 13u)
        {
            float3 color = c == 0u ? float3(1,0,0) :
                           c == 1u ? float3(0,1,0) :
                           c == 2u ? float3(0,0,1) : float3(1,1,0);
            result += color * cascadeWeight;
            remainingWeight = max(remainingWeight - cascadeWeight, 0.0f);
            continue;
        }
        // Scale sampling bias proportionally to cascade spacing so coarse outer
        // cascades do not suffer Chebyshev self-shadowing dark rings on curved
        // concave vaults while keeping tight 0.15m bias on Cascade 0 (1.5m).
        float cascadeBiasScale = max(spacing / 1.5f, 1.0f);
        float3 cascadeBiasedPos = worldPosition
            + safeNormal * (normalBias * cascadeBiasScale)
            + safeViewDirection * (viewBias * cascadeBiasScale);
        float3 cascadeIrradiance = sampleFlaxDDGIIrradianceCascade(
            ddgi, probesData, probesDistance, probesIrradiance,
            worldPosition, safeNormal, c, spacing, cascadeBiasedPos, debugView == 12u);
        result += cascadeIrradiance * cascadeWeight;
        remainingWeight = max(remainingWeight - cascadeWeight, 0.0f);
        if (remainingWeight <= 1.0e-6f)
            break;
    }

    if (debugView == 12u || debugView == 13u) return result;
    if (remainingWeight > 1.0e-6f)
        result += ddgi.fallbackIrradiance.rgb * remainingWeight;

    // The display gain belongs to the final light pass, outside the loop.
    return feedbackCascade >= 0 ? result : result * ddgi.indirectLightingIntensity;
}

#endif // FLAX_DDGI_COMMON_SLANG
