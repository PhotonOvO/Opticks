// ddgi_flax_update_irradiance.slang - Flax-style irradiance update.
// One 8x8 group updates one active probe tile; the active-list slot is also
// the trace texture row, so no per-texel active-list search is required.

#include "shader_io.h"
#include "flax_ddgi_common.slang"
#include "ddgi_common.slang"

[[vk::binding(0, 0)]] Texture2D<float4> probesTrace                  DEMO_REGISTER(t0);
[[vk::binding(1, 0)]] RWTexture2D<float4> probesData                 DEMO_REGISTER(u3);
[[vk::binding(2, 0)]] RWTexture2D<float4> probesIrradianceOut        DEMO_REGISTER(u0);
[[vk::binding(3, 0)]] RWTexture2D<float4> probesIrradianceHist       DEMO_REGISTER(u2);
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> activeProbes             DEMO_REGISTER(u1);
[[vk::binding(5, 0)]] StructuredBuffer<FlaxDDGIData> ddgiData            DEMO_REGISTER(t3);
static FlaxDDGIData ddgi = ddgiData[0];
struct FlaxDDGICascadePush
{
    uint cascadeIndex;
};
[[vk::push_constant]] ConstantBuffer<FlaxDDGICascadePush> cascadePush;

[numthreads(8, 8, 1)]
void CS_UpdateIrradiance(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    static const uint kTileSize = 8;
    uint cascadeIndex = cascadePush.cascadeIndex;

    uint activeSlot = groupId.x;
    uint probeIndex;
    uint requiredState;
    if (!getProbeUpdateSelection(
            ddgi, activeProbes, cascadeIndex, activeSlot, probeIndex, requiredState)) return;
    uint3 probeCoords = getProbeCoords(ddgi, probeIndex);
    uint scrolledIdx = getScrollingProbeIndex(ddgi, cascadeIndex, probeCoords);
    uint2 probeTile = getProbeTexelCoords(ddgi, cascadeIndex, scrolledIdx);
    uint2 texel = probeTile * kTileSize + groupThreadId.xy;

    float4 probeData = probesData.Load(int2(probeTile));
    uint state = decodeProbeState(probeData);
    if (!probeMatchesUpdateState(probeData, requiredState))
        return;
    float attention = decodeProbeAttention(probeData);
    float activeAttention = clamp(attention, kDDGIProbeAttentionMin, kDDGIProbeAttentionMax);

    float3 accumulated = float3(0, 0, 0);
    float accumulatedWeight = 0.0f;
    uint2 interiorTexel = flaxProbeTileInteriorTexel(
        groupThreadId.xy, kDDGIProbeIrradianceResolution);
    float2 octahedralCoord =
        ((float2(interiorTexel - uint2(1u, 1u)) + 0.5f)
         / float(kDDGIProbeIrradianceResolution)) * 2.0f - 1.0f;
    float3 texelDirection = flaxOctahedralDecode(octahedralCoord);
    const uint raysCount = uint(ddgi.viewPos.w);
    const bool isHardware = ddgi.radianceSourceParams.y != 0u;
    for (uint r = 0; r < raysCount; r++)
    {
        float4 traceData = probesTrace.Load(int3(uint2(r, activeSlot + cascadeIndex * ddgi.radianceSourceParams.w), 0));
        // Skip hardware backface hits (negative w) so solid-wall interior hits
        // never contaminate front-hemisphere irradiance.
        if (isHardware && traceData.w < 0.0f)
            continue;
        // Miss rays carry sky radiance and must participate in the directional
        // irradiance integral just like surface hits.
        float3 rayDirection = flaxSphericalFibonacci(float(r), float(raysCount));
        float rayWeight = saturate(dot(texelDirection, rayDirection));
        accumulated += traceData.rgb * rayWeight;
        accumulatedWeight += rayWeight;
    }

    float3 irradiance = accumulatedWeight > 0.0f
        ? accumulated / accumulatedWeight : float3(0, 0, 0);
    float4 historyIrradiance = probesIrradianceHist.Load(int2(texel));
    bool historyValid = historyIrradiance.a > 0.0f;
    float3 historyLinear = pow(max(historyIrradiance.rgb, float3(0, 0, 0)),
                               ddgi.irradianceGamma);
    float historyWeight = flaxIrradianceHistoryWeight(
        ddgi, state, historyValid, irradiance, historyLinear);
    irradiance = lerp(irradiance, historyLinear, historyWeight);
    irradiance = pow(max(irradiance, float3(0, 0, 0)), 1.0f / ddgi.irradianceGamma);

    // Keep both parity atlases coherent under the partial per-frame probe
    // budget. The history read happens before these stores in this invocation.
    float4 encodedIrradiance = float4(irradiance, activeAttention);
    probesIrradianceOut[texel] = encodedIrradiance;
    probesIrradianceHist[texel] = encodedIrradiance;
    if (all(groupThreadId.xy == uint2(0u, 0u)))
    {
        if (isHardware)
        {
#ifdef HMOBILE_CINEMATIC
            // The cinematic hardware grid traces static geometry. Once a
            // probe is usable, refresh its lighting without walking its
            // position or invalidating it between budget cycles. Scrolling
            // or a grid reset reactivates the cell and runs relocation again.
            if (state == kDDGIProbeStateActive)
                return;
            activeAttention = kDDGIProbeAttentionMin;
#endif
            // NVIDIA RTXGI ray-based probe relocation & wall-interior classification
            // (zero extra rays, zero extra passes, mobile-budget friendly).
            const float spacing = ddgi.probesOriginAndSpacing[cascadeIndex].w;
            const float distanceLimit = flaxProbeDistanceLimit(ddgi, cascadeIndex);
            const float minFrontfaceDist = min(spacing * 0.30f, 0.75f);
            const float relocateLimit = spacing * 0.45f;

            uint backfaceCount = 0u;
            float closestBackfaceDist = 1.0e9f;
            float3 closestBackfaceDir = float3(0, 0, 0);
            float closestFrontfaceDist = 1.0e9f;
            float3 closestFrontfaceDir = float3(0, 0, 0);
            float farthestFrontfaceDist = 0.0f;
            float3 farthestFrontfaceDir = float3(0, 1, 0);

            for (uint r = 0; r < raysCount; r++)
            {
                float d = probesTrace.Load(int3(uint2(r, activeSlot + cascadeIndex * ddgi.radianceSourceParams.w), 0)).w;
                float3 dir = flaxSphericalFibonacci(float(r), float(raysCount));
                if (d < 0.0f)
                {
                    backfaceCount++;
                    float bd = -d;
                    if (bd < closestBackfaceDist)
                    {
                        closestBackfaceDist = bd;
                        closestBackfaceDir = dir;
                    }
                }
                else
                {
                    if (d < closestFrontfaceDist)
                    {
                        closestFrontfaceDist = d;
                        closestFrontfaceDir = dir;
                    }
                    if (d > farthestFrontfaceDist)
                    {
                        farthestFrontfaceDist = d;
                        farthestFrontfaceDir = dir;
                    }
                }
            }

            float3 curOffset = probeData.xyz * spacing;
            float3 newOffset = curOffset;
            float backfaceRatio = float(backfaceCount) / max(float(raysCount), 1.0f);

            if (backfaceRatio > 0.25f && closestBackfaceDist < 1.0e8f)
            {
                // Probe is inside solid geometry: push out through the nearest backface.
                newOffset = curOffset + closestBackfaceDir * (closestBackfaceDist + minFrontfaceDist * 0.5f);
            }
            else if (closestFrontfaceDist < minFrontfaceDist)
            {
                // Probe is grazing a wall: push gently toward open space away from the wall.
                float3 escapeDir = dot(closestFrontfaceDir, farthestFrontfaceDir) <= 0.0f
                    ? farthestFrontfaceDir : -closestFrontfaceDir;
                newOffset = curOffset + escapeDir * (minFrontfaceDist - closestFrontfaceDist);
            }

            float offsetLen = length(newOffset);
            if (offsetLen > relocateLimit && offsetLen > 1.0e-6f)
                newOffset *= relocateLimit / offsetLen;

            float moveDist = length(newOffset - curOffset);
            if (backfaceRatio > 0.25f && moveDist < spacing * 0.02f)
            {
                // Still trapped inside a thick stone wall/vault after hitting relocation limit:
                // deactivate with sentinel xyz=(0.9,0.9,0.9) so CS_Classify keeps it excluded.
                probesData[probeTile] = encodeProbeData(
                    float3(0.9f, 0.9f, 0.9f), kDDGIProbeStateInactive, 0.0f);
            }
            else
            {
                uint nextState = moveDist > spacing * 0.04f
                    ? kDDGIProbeStateActivated : kDDGIProbeStateActive;
#ifdef HMOBILE_CINEMATIC
                // The just-computed moments belong to the traced location.
                if (nextState == kDDGIProbeStateActive)
                    newOffset = curOffset;
#endif
                probesData[probeTile] = encodeProbeData(
                    newOffset / max(spacing, 1.0e-4f), nextState, activeAttention);
            }
        }
        else
        {
            probesData[probeTile] = encodeProbeData(
                probeData.xyz, kDDGIProbeStateActive, activeAttention);
        }
    }
}
