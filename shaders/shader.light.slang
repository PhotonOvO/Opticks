#if defined(HMOBILE_APPLE_TILE) && defined(DEMO_METAL)
#include "hmobile_tile_experiment.h"
#endif
// The CPU uploads four packed 16-bit bounds (8 bytes per light).
#ifdef MGIP_COMPACT_RASTER
typedef uint2 CoarseBounds;
#else
typedef uint16_t4 CoarseBounds;
#endif
#ifdef MGIP_TILE_DEFERRED
#define GPU_DRIVEN_SPLIT_SUM_IBL 1
[[vk::input_attachment_index(0)]] [[vk::binding(0,2)]] SubpassInput<float4> tileBase;
[[vk::input_attachment_index(1)]] [[vk::binding(1,2)]] SubpassInput<float4> tileMaterial;
[[vk::input_attachment_index(2)]] [[vk::binding(2,2)]] SubpassInput<float4> tileEmissive;
[[vk::input_attachment_index(3)]] [[vk::binding(3,2)]] SubpassInput<float4> tileDepth;
#endif
// LightPass shader: deferred PBR lighting with coarse point-light culling and cascaded shadow maps.

#include "local_light_buffer.h"
// DDGI SampleProbe (Wave D3-1): include-only module; pulls in ddgi_common.slang,
// whose signNotZero overloads replace the local copy this file used to define.
#include "ddgi_sample_probe.slang"

#if defined(DEMO_METAL) && !defined(GPU_DRIVEN_SPLIT_SUM_IBL)
// Metal uses one argument-table layout for both lighting modules. Keep the
// optional IBL resources active so later texture and sampler slots stay fixed.
#define GPU_DRIVEN_SPLIT_SUM_IBL 1
#endif

#ifdef DEMO_METAL
[[vk::binding(LBindTextures, LSetTextures)]]
Texture2D<float4> inTextureResources[LLightingTextureCapacity];
[[vk::binding(LBindSharedTextureSampler, LSetTextures)]]
SamplerState inTextureSampler;
DemoMetalSampler2D getBindlessTexture(uint index)
{
    return makeDemoMetalSampler2D(inTextureResources[index], inTextureSampler);
}
#else
// Vulkan spelling of the same table. The capacity has to match the descriptor
// count the CPU binds at (LSetTextures, LBindTextures): updateLightingArgumentTable
// sizes that binding with kLightPassTextureCount (== LLightingTextureCapacity)
// and only ever writes that many elements. The Metal path above uses the same
// capacity for the same table.
[[vk::binding(LBindTextures, LSetTextures)]]
Sampler2D inTexture[LLightingTextureCapacity];
#define getBindlessTexture(index) inTexture[index]
#endif

#ifdef GPU_DRIVEN_SPLIT_SUM_IBL
[[vk::binding(LBindIBLIrradiance, LSetTextures)]]
SamplerCube iblIrradianceMap;
[[vk::binding(LBindIBLPrefiltered, LSetTextures)]]
SamplerCube iblPrefilteredMap;
[[vk::binding(LBindIBLBrdfLut, LSetTextures)]]
Sampler2D iblBrdfLut;
#endif
[[vk::binding(LBindShadowMap, LSetTextures)]]
Sampler2DArray shadowMap;
// Cube maps for split-sum IBL
[[vk::binding(2, 0)]]
StructuredBuffer<StoredLocalLight> pointLightBuffer;

[[vk::binding(3, 0)]]
StructuredBuffer<CoarseBounds> pointLightXYCoarseCullIndicesBuffer;

[[vk::binding(4, 0)]]
ConstantBuffer<LightCoarseCullingUniforms> lightCoarseCulling;

[[vk::binding(5, 0)]]
StructuredBuffer<uint> clusterLightCounts;

[[vk::binding(6, 0)]]
StructuredBuffer<uint> clusterLightIndices;

[[vk::binding(7, 0)]]
ConstantBuffer<ClusteredLightUniforms> clusteredLight;

[[vk::binding(8, 0)]]
StructuredBuffer<StoredLocalLight> spotLightBuffer;

[[vk::binding(LBindCamera, LSetScene)]]
ConstantBuffer<CameraUniforms> camera;

[[vk::binding(LBindLighting, LSetScene)]]
ConstantBuffer<LightingUniforms> lighting;
[[vk::binding(LBindPostProcess, LSetScene)]]
ConstantBuffer<PostProcessUniforms> postProcess;

// Tile shading can dynamically index the constant buffer instead of materializing
// three four-cascade arrays per fragment. Compute passes keep their own grid.
#ifdef HMOBILE_APPLE_TILE
#define FLAX_TILE_LIGHTING_GRID
// Keep the original diagnostic pipeline as the default for tools.
[[vk::constant_id(0)]] const bool productionLighting = false;
#else
static const bool productionLighting = false;
#endif
#include "flax_ddgi_common.slang"

STATIC_CONST int kGBufferBaseColorIndex = 0;
STATIC_CONST int kGBufferPackedNormalMaterialIndex = 1;
STATIC_CONST int kGBufferEmissiveIndex             = 2;
STATIC_CONST int kGBufferDepthIndex                = 3;
STATIC_CONST int kSceneColorHdrIndex               = 4;
STATIC_CONST int kBloomHalfIndex                   = 5;
STATIC_CONST int kBloomQuarterIndex                = 6;
STATIC_CONST int kVelocityIndex                    = 7;
STATIC_CONST int kSceneColorHistoryReadIndex       = 8;
STATIC_CONST int kSceneColorHistoryWriteIndex      = 9;
STATIC_CONST int kIBLEnvironmentIndex              = 10;
STATIC_CONST int kAOTextureIndex                   = 11;
STATIC_CONST int kSSRTextureIndex                  = 12;
STATIC_CONST int kBloomEighthIndex                 = 13;
STATIC_CONST int kBloomSixteenthIndex              = 14;
STATIC_CONST int kBloomThirtySecondIndex           = 15;
STATIC_CONST int kBloomUpsampleSixteenthIndex      = 16;
STATIC_CONST int kBloomUpsampleEighthIndex         = 17;
STATIC_CONST int kBloomUpsampleQuarterIndex        = 18;
STATIC_CONST int kBloomOutputIndex                 = 19;
STATIC_CONST int kColorGradingLutIndex             = 20;
STATIC_CONST int kDDGIIrradianceAtlasIndex         = 21;
STATIC_CONST int kDDGIDepthAtlasIndex              = 22;
// Flax DDGI (FGI-061): additional textures for cascaded probe sampling
STATIC_CONST int kFlaxDDGIProbesDataIndex          = 23;
STATIC_CONST int kFlaxDDGIProbesDistanceIndex      = 24;
STATIC_CONST int kFlaxDDGIProbesIrradianceIndex    = 25;
// Pure RT GI: screen-space irradiance produced by the inline-RayQuery RTGI kernel.
STATIC_CONST int kRTGIIrradianceIndex              = 26;
// RT specular reflection radiance (T3.1); a < 0 marks "not traced" (rough/sky).
STATIC_CONST int kRTReflectionIndex                = 27;
// T6.3 RTGI debug views: raw diffuse / raw reflection / temporal history.
STATIC_CONST int kRTGIDiffuseRawDebugIndex         = 28;
STATIC_CONST int kRTReflectionRawDebugIndex        = 29;
STATIC_CONST int kRTGIDiffuseHistoryDebugIndex     = 30;
// Phase 3C: 2.B Stochastic RT Direct Lighting (demodulated diffuse + GGX specular).
STATIC_CONST int kRTDirectDiffuseIndex             = 31;
STATIC_CONST int kRTDirectSpecularIndex            = 32;
STATIC_CONST float PI                   = 3.14159265359;
STATIC_CONST float TWO_PI               = 6.28318530718;
STATIC_CONST float kEquirectSpecularFallbackWeight = 1.0;

// signNotZero(float2) now comes from ddgi_common.slang (identical semantics);
// the local definition was removed to avoid an overload redefinition.

float3 decodeNormalOct(float2 encoded)
{
    float2 f = encoded * 2.0 - 1.0;
    float3 n = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    if(n.z < 0.0)
    {
        n.xy = (1.0 - abs(n.yx)) * signNotZero(n.xy);
    }
    return normalize(n);
}

float saturateRoughness(float roughness)
{
    return clamp(roughness, 0.045, 1.0);
}

float NDF_GGX(float NdotH, float roughness)
{
    float a = roughness * roughness;
    float a2 = a * a;
    float NdotH2 = NdotH * NdotH;
    float denom = NdotH2 * (a2 - 1.0) + 1.0;
    return a2 / max(PI * denom * denom, 1e-5);
}

float Geometry_SchlickGGX(float NdotV, float roughness)
{
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return NdotV / lerp(NdotV, 1.0, k);
}

float Geometry_Smith(float NdotV, float NdotL, float roughness)
{
    return Geometry_SchlickGGX(NdotV, roughness) * Geometry_SchlickGGX(NdotL, roughness);
}

vec3 Fresnel_Schlick(float cosTheta, vec3 F0)
{
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

vec3 Fresnel_Schlick_Roughness(float cosTheta, vec3 F0, float roughness)
{
    vec3 grazing = max(vec3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness), F0);
    return F0 + (grazing - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

vec2 approximateEnvironmentBRDF(float NdotV, float roughness)
{
    const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);
    const vec4 c1 = vec4( 1.0,  0.0425,  1.040, -0.040);
    vec4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * NdotV)) * r.x + r.y;
    return vec2(-1.04, 1.04) * a004 + r.zw;
}

float2 directionToEquirectUv(vec3 direction)
{
    vec3 d = normalize(direction);
    float u = atan2(d.z, d.x) / TWO_PI + 0.5;
    float v = asin(clamp(d.y, -1.0, 1.0)) / PI + 0.5;
    return float2(u, 1.0 - v);
}

vec3 sampleEquirectEnvironment(vec3 direction, float mipLevel)
{
    return max(getBindlessTexture(kIBLEnvironmentIndex).SampleLevel(directionToEquirectUv(direction), mipLevel).rgb, 0.0);
}

float2 clipPositionToFramebufferUv(float2 clipPosition)
{
    return demoClipPositionToFramebufferUv(clipPosition);
}

float2 framebufferUvToNdc(float2 uv)
{
    return demoFramebufferUvToNdc(uv);
}

float2 ndcToFramebufferUv(float2 ndc)
{
    return demoNdcToFramebufferUv(ndc);
}

vec3 reconstructWorldPosition(float2 uv, float depth)
{
    float4 clipPos = float4(framebufferUvToNdc(uv), depth, 1.0);
    float4 worldPos = mul(camera.inverseViewProjection, clipPos);
    return worldPos.xyz / worldPos.w;
}

vec3 reconstructWorldRay(float2 uv)
{
    float2 ndc = framebufferUvToNdc(uv);
    float4 clipPos = float4(ndc, 1.0, 1.0);
    float4 worldPos = mul(camera.inverseViewProjection, clipPos);
    return normalize(worldPos.xyz / max(worldPos.w, 1.0e-5) - camera.cameraPosition);
}

vec3 evaluateEnvironmentBackground(float2 uv)
{
    const bool useIBL = lighting.light.iblParams.x > 0.5 && lighting.light.iblParams.w > 0.5;
    if(!useIBL)
    {
        return vec3(0.0, 0.0, 0.0);
    }
    return sampleEquirectEnvironment(reconstructWorldRay(uv), 0.0) * lighting.light.iblParams.y;
}

bool tileContainsLight(CoarseBounds packedBounds, uint2 tileCoord)
{
#ifdef MGIP_COMPACT_RASTER
    uint4 bounds = uint4(packedBounds.x & 65535u, packedBounds.x >> 16,
                         packedBounds.y & 65535u, packedBounds.y >> 16);
#else
    uint4 bounds = uint4(packedBounds);
#endif
    const uint tileStartX = uint(bounds.x);
    const uint tileCountX = uint(bounds.y);
    const uint tileStartY = uint(bounds.z);
    const uint tileCountY = uint(bounds.w);
    if(tileCountX == 0 || tileCountY == 0)
    {
        return false;
    }

    return tileCoord.x >= tileStartX && tileCoord.x < tileStartX + tileCountX
        && tileCoord.y >= tileStartY && tileCoord.y < tileStartY + tileCountY;
}

uint2 computeLightTileCoord(float2 uv)
{
    const uint screenWidth = uint(lightCoarseCulling.screenTileInfo.x);
    const uint screenHeight = uint(lightCoarseCulling.screenTileInfo.y);
    const uint tileCountX = max(uint(lightCoarseCulling.screenTileInfo.z), 1u);
    const uint tileCountY = max(uint(lightCoarseCulling.screenTileInfo.w), 1u);
    const uint pixelX = min(uint(uv.x * float(screenWidth)), max(screenWidth, 1u) - 1u);
    const uint pixelY = min(uint(uv.y * float(screenHeight)), max(screenHeight, 1u) - 1u);
    return uint2(
        min(pixelX / LTileSizeX, tileCountX - 1u),
        min(pixelY / LTileSizeY, tileCountY - 1u));
}

uint countCoarseCulledPointLights(uint2 tileCoord)
{
    uint hitCount = 0u;
    const uint pointLightCount = uint(lightCoarseCulling.lightCountInfo.x);
    for(uint lightIndex = 0; lightIndex < pointLightCount; ++lightIndex)
    {
        if(tileContainsLight(pointLightXYCoarseCullIndicesBuffer[lightIndex], tileCoord))
        {
            hitCount += 1u;
        }
    }
    return hitCount;
}

vec3 computeCoarseCullHeatmap(float2 uv, vec3 baseColor, bool hasGeometry)
{
    const uint screenWidth = uint(lightCoarseCulling.screenTileInfo.x);
    const uint screenHeight = uint(lightCoarseCulling.screenTileInfo.y);
    const uint pixelX = min(uint(uv.x * float(screenWidth)), max(screenWidth, 1u) - 1u);
    const uint pixelY = min(uint(uv.y * float(screenHeight)), max(screenHeight, 1u) - 1u);
    const uint hitCount = countCoarseCulledPointLights(computeLightTileCoord(uv));
    const float heat = saturate(float(hitCount) / 16.0);

    vec3 heatColor = vec3(0.015, 0.020, 0.030);
    heatColor = lerp(heatColor, vec3(0.020, 0.220, 0.900), smoothstep(0.00, 0.25, heat));
    heatColor = lerp(heatColor, vec3(0.000, 0.850, 0.900), smoothstep(0.20, 0.45, heat));
    heatColor = lerp(heatColor, vec3(0.950, 0.900, 0.050), smoothstep(0.40, 0.70, heat));
    heatColor = lerp(heatColor, vec3(1.000, 0.120, 0.020), smoothstep(0.65, 1.00, heat));

    if(hitCount == 0u)
    {
        heatColor = hasGeometry ? baseColor * 0.08 : heatColor;
    }

    const bool gridLine = (pixelX % LTileSizeX) == 0u || (pixelY % LTileSizeY) == 0u;
    if(gridLine)
    {
        heatColor = max(heatColor, vec3(0.78, 0.84, 0.92));
    }

    return hasGeometry ? lerp(baseColor * 0.18, heatColor, 0.88) : heatColor;
}

float computeViewDepth(vec3 worldPos)
{
    float4 viewPos = mul(camera.view, float4(worldPos, 1.0));
    return abs(viewPos.z);
}

// xy = shadow UV, z = reverse-Z receiver depth, w = valid projection.
// The PCF footprint must remain inside the texture; invalid projections fall
// through to a coarser cascade instead of relying on sampler address behavior.
float4 projectCSMShadowCascade(vec3 worldPos, int cascadeIdx)
{
    float4 shadowClip = mul(lighting.light.worldToShadow[cascadeIdx], float4(worldPos, 1.0));
    if(!(abs(shadowClip.w) > 1.0e-6))
        return float4(0.0);

    float3 shadowNdc = shadowClip.xyz / shadowClip.w;
    float2 shadowUv = demoNdcToFramebufferUv(shadowNdc.xy);
    const float texelSize = max(lighting.light.shadowMetrics.x, 1.0e-7);
#ifdef HMOBILE_CINEMATIC
    float pcfSafeMarginUv = 6.0 * texelSize;
    if(cascadeIdx == 0 && camera.shadowDirectionAndSlopeBias.z > 0.)
        pcfSafeMarginUv += max(0., .5 - .5 * camera.shadowDirectionAndSlopeBias.z * texelSize);
#else
    const float pcfSafeMarginUv = (float(LCascadePcfRadius) + 0.5) * texelSize;
#endif
    const float edgeDistanceUv = min(
        min(shadowUv.x, 1.0 - shadowUv.x),
        min(shadowUv.y, 1.0 - shadowUv.y));
    const bool validProjection =
        shadowNdc.z > 0.0 && shadowNdc.z < 1.0
        && edgeDistanceUv >= pcfSafeMarginUv;

    return float4(shadowUv, shadowNdc.z, validProjection ? 1.0 : 0.0);
}

// Blend only inside a small, texel-quantized texture-edge protection band.
// CSM fitting snaps cascade centers to the same texel grid, so a fixed world
// point cannot acquire a continuously changing blend weight from camera yaw.
float cascadeCoverageBlendWeight(float2 shadowUv)
{
    const float texelSize = max(lighting.light.shadowMetrics.x, 1.0e-7);
    const float edgeDistanceUv = min(
        min(shadowUv.x, 1.0 - shadowUv.x),
        min(shadowUv.y, 1.0 - shadowUv.y));
#ifdef HMOBILE_CINEMATIC
    return 1.0 - smoothstep(6.0, 144.0, edgeDistanceUv / texelSize);
#else
    const float edgeDistanceTexels = floor(max(edgeDistanceUv / texelSize, 0.0));
    const float blendStartTexels =
        float(LCascadePcfGuardTexels - LCascadeCoverageBlendTexels);
    const float blendEndTexels = float(LCascadePcfGuardTexels);
    return 1.0 - smoothstep(blendStartTexels, blendEndTexels, edgeDistanceTexels);
#endif
}

#ifdef HMOBILE_CINEMATIC
#include "hmobile_quality_lighting.h"
#endif
// Full-precision D32 manual PCF with smooth sub-texel weighting.
float sampleCSMShadowCascade(int cascadeIdx, float4 projection)
{
    // Normal-offset bias already resolves slope-dependent acne; keep receiver
    // depth bias minimal so thin architectural trims (window shutters, awnings)
    // do not get double-biased and leak sunlight.
    const float worldTexel = max(lighting.light.cascadeSplitDistances.worldTexelSize[cascadeIdx], 0.001);
    const float receiverBiasWorld = max(lighting.light.shadowMetrics.y, worldTexel * 0.25);
    const float invDepthRange = max(lighting.light.cascadeSplitDistances.invDepthRange[cascadeIdx], 0.0);
    const float bias = receiverBiasWorld * invDepthRange;
    const float receiverDepth = saturate(projection.z + bias);

    const float texelSize = lighting.light.shadowMetrics.x;
#ifdef HMOBILE_CINEMATIC
    // Move taps only, retaining the original UV for coverage and cascade blending.
    float2 uv = projection.xy;
    if (cascadeIdx == 0 && camera.shadowDirectionAndSlopeBias.z > 0.)
        uv -= max(0., .5 - .5 * camera.shadowDirectionAndSlopeBias.z * texelSize);
    return qualityPenumbra(cascadeIdx,uv,receiverDepth,texelSize,worldTexel,invDepthRange);
#endif
    const float2 texelPos = projection.xy / texelSize - 0.5;
    const float2 baseTexel = floor(texelPos);
    const float2 fracUv = saturate(texelPos - baseTexel);
#ifdef HMOBILE_APPLE_TILE
    // For radius 1 the separable weights are [1-f, 1, f] / 2. Blend
    // overlapping 2x2 sums to reproduce the same nine depth comparisons.
    // Sum all lanes so the backend's gather component order is irrelevant.
    if (LCascadePcfRadius == 1)
    {
        float2 uv0 = baseTexel * texelSize;
        float2 uv1 = (baseTexel + 1.0) * texelSize;
        float4 d00 = shadowMap.GatherRed(float3(uv0, cascadeIdx));
        float4 d10 = shadowMap.GatherRed(float3(uv1.x, uv0.y, cascadeIdx));
        float4 d01 = shadowMap.GatherRed(float3(uv0.x, uv1.y, cascadeIdx));
        float4 d11 = shadowMap.GatherRed(float3(uv1, cascadeIdx));
        float4 quarter = float4(0.25);
        float v00 = dot(float4(receiverDepth >= d00), quarter);
        float v10 = dot(float4(receiverDepth >= d10), quarter);
        float v01 = dot(float4(receiverDepth >= d01), quarter);
        float v11 = dot(float4(receiverDepth >= d11), quarter);
        return lerp(lerp(v00, v10, fracUv.x), lerp(v01, v11, fracUv.x), fracUv.y);
    }
#endif
#ifdef MGIP_TILE_DEFERRED
    // 2x2 bilinear-filtered 3x3 GatherRed footprint (4 gathers = 16 taps, smooth penumbra).
    const float2 origin = (baseTexel + 1.0) * texelSize;
    float4 g00 = shadowMap.GatherRed(float3(origin + float2(-texelSize, -texelSize), cascadeIdx));
    float4 g10 = shadowMap.GatherRed(float3(origin + float2( texelSize, -texelSize), cascadeIdx));
    float4 g01 = shadowMap.GatherRed(float3(origin + float2(-texelSize,  texelSize), cascadeIdx));
    float4 g11 = shadowMap.GatherRed(float3(origin + float2( texelSize,  texelSize), cascadeIdx));
    float4 v00 = float4(receiverDepth >= g00);
    float4 v10 = float4(receiverDepth >= g10);
    float4 v01 = float4(receiverDepth >= g01);
    float4 v11 = float4(receiverDepth >= g11);
    return (dot(v00, float4(1.0)) + dot(v10, float4(1.0))
          + dot(v01, float4(1.0)) + dot(v11, float4(1.0))) * (1.0 / 16.0);
#else
    // Bilinear-weighted 4x4 PCF over the 3x3 neighborhood (smooth edges, no 6-bit depth banding).
    float visibility = 0.0;
    float weightSum = 0.0;
    [unroll]
    for(int y = -LCascadePcfRadius; y <= LCascadePcfRadius; ++y)
    {
        float wy = (y == -LCascadePcfRadius) ? (1.0 - fracUv.y)
                 : (y ==  LCascadePcfRadius) ? fracUv.y : 1.0;
        [unroll]
        for(int x = -LCascadePcfRadius; x <= LCascadePcfRadius; ++x)
        {
            float wx = (x == -LCascadePcfRadius) ? (1.0 - fracUv.x)
                     : (x ==  LCascadePcfRadius) ? fracUv.x : 1.0;
            float w = wx * wy;
            float2 sampleUv = (baseTexel + float2(float(x) + 0.5, float(y) + 0.5)) * texelSize;
            float shadowDepth = shadowMap.SampleLevel(float3(sampleUv, float(cascadeIdx)), 0.0).r;
            visibility += ((receiverDepth >= shadowDepth) ? 1.0 : 0.0) * w;
            weightSum += w;
        }
    }
    return weightSum > 0.0 ? (visibility / weightSum) : 1.0;
#endif
}

float sampleCSMShadow(vec3 worldPos, vec3 N, vec3 L)
{
    const int cascadeCount = clamp(int(lighting.light.shadowMetrics.w + 0.5), 1, LCascadeCount);
    const float slopeSin = sqrt(saturate(1.0 - pow(saturate(dot(N, L)), 2.0)));
    int selectedCascade = -1;
    float4 selectedProjection = float4(0.0);
    [unroll]
    for(int cascadeIdx = 0; cascadeIdx < LCascadeCount; ++cascadeIdx)
    {
        if(cascadeIdx < cascadeCount && selectedCascade < 0)
        {
            const float worldTexel = max(lighting.light.cascadeSplitDistances.worldTexelSize[cascadeIdx], 0.001);
            const float normalOffset = max(lighting.light.shadowMetrics.z, worldTexel * (0.5 + 1.0 * slopeSin));
            const float4 projection = projectCSMShadowCascade(worldPos + N * normalOffset, cascadeIdx);
            if(projection.w > 0.5)
            {
                selectedCascade = cascadeIdx;
                selectedProjection = projection;
            }
        }
    }

    // No cascade covers this receiver: return the neutral unshadowed signal.
    if(selectedCascade < 0)
        return 1.0;

    float coverageBlend = cascadeCoverageBlendWeight(selectedProjection.xy);
#ifdef HMOBILE_CINEMATIC
    if(selectedCascade == 0 && camera.shadowDirectionAndSlopeBias.w > 0.)
    {
        // Finish the transition inside the 768-texel half-width. Euclidean
        // distance also bounds both light-space coordinates, even on a turn.
        float radius = distance(worldPos,camera.cameraPosition) /
                       max(.001,lighting.light.cascadeSplitDistances.worldTexelSize.x);
        coverageBlend = max(coverageBlend, camera.shadowDirectionAndSlopeBias.w * smoothstep(560.,748.,radius));
    }
#endif
    float visibility = 1.;
    if (coverageBlend < 1.)
        visibility = sampleCSMShadowCascade(selectedCascade, selectedProjection);
    if(coverageBlend > 0.0)
    {
        // Neutral is the strict outer-coverage fallback. Only the adjacent scale
        // may replace it, and only when that projection is independently valid.
        float fallbackVisibility = 1.0;
        if(selectedCascade < cascadeCount - 1)
        {
            const int fallbackCascade = selectedCascade + 1;
            const float fbTexel = max(lighting.light.cascadeSplitDistances.worldTexelSize[fallbackCascade], 0.001);
            const float fbNormalOffset = max(lighting.light.shadowMetrics.z, fbTexel * (0.5 + 1.0 * slopeSin));
            const float4 fallbackProjection =
                projectCSMShadowCascade(worldPos + N * fbNormalOffset, fallbackCascade);
            if(fallbackProjection.w > 0.5)
            {
                fallbackVisibility =
                    sampleCSMShadowCascade(fallbackCascade, fallbackProjection);
            }
        }
        visibility = lerp(visibility, fallbackVisibility, coverageBlend);
    }

    return visibility;
}

vec3 evaluateDirectBRDF(vec3 N, vec3 V, vec3 L, vec3 radiance, vec3 baseColor, float metallic, float roughness)
{
    float NdotL = dot(N, L);
    if(NdotL <= 0.0)
        return vec3(0.0);

    vec3 H = normalize(V + L);
    float NdotV = max(dot(N, V), 0.001);
    float NdotH = max(dot(N, H), 0.0);
    float VdotH = max(dot(V, H), 0.0);

    vec3 F0 = lerp(vec3(0.04, 0.04, 0.04), baseColor, metallic);
    float D = NDF_GGX(NdotH, roughness);
    vec3 F = Fresnel_Schlick(VdotH, F0);
    float G = Geometry_Smith(NdotV, NdotL, roughness);

    vec3 numerator = D * G * F;
    float denominator = max(4.0 * NdotV * NdotL, 0.001);
    vec3 specular = numerator / denominator;

    vec3 kS = F;
    vec3 kD = (1.0 - kS) * (1.0 - metallic);
    vec3 diffuse = kD * baseColor / PI;

    return (diffuse + specular) * radiance * NdotL;
}

struct DirectionalLightEvaluation
{
    vec3 color;
    float shadowSignal;
};

DirectionalLightEvaluation evaluateDirectionalLight(
    vec3 N,
    vec3 V,
    vec3 worldPos,
    vec3 baseColor,
    float metallic,
    float roughness)
{
    vec3 L = normalize(lighting.light.lightDirectionAndShadowStrength.xyz);
    vec3 radiance = lighting.light.lightColorAndNormalBias.rgb;
    vec3 direct = evaluateDirectBRDF(N, V, L, radiance, baseColor, metallic, roughness);

    const float shadowStrength = saturate(lighting.light.lightDirectionAndShadowStrength.w);
    float shadowVisibility = shadowStrength > 0.0 ? sampleCSMShadow(worldPos, N, L) : 1.0;
#ifdef MGIP_DYNAMIC_CSM
    const int dynamicLayer = int(lighting.light.shadowMetrics.w);
    if (shadowStrength > 0.0 && dynamicLayer > 0 && dynamicLayer < LCascadeCount && shadowVisibility > 0.0)
    {
        float4 projection = projectCSMShadowCascade(worldPos, dynamicLayer);
#ifdef HMOBILE_CINEMATIC
        // The actor only uses the top-left 1536 square of its array slice.
        // Constrain the entire PCF disk to rendered depth (max radius 4.5).
        const float actorScale = min(1.,1536. * lighting.light.shadowMetrics.x);
        projection.xy *= actorScale;
        float2 guard = min(projection.xy,actorScale - projection.xy);
        if (min(guard.x,guard.y) < 6.*lighting.light.shadowMetrics.x)
            projection.w = 0.;
#endif
        if (projection.w > 0.5)
            shadowVisibility = min(shadowVisibility, sampleCSMShadowCascade(dynamicLayer, projection));
    }
#endif
    float directVisibility = lerp(1.0, shadowVisibility, shadowStrength);
    DirectionalLightEvaluation result;
    result.color = direct * directVisibility;
    result.shadowSignal = directVisibility;
    return result;
}

vec3 evaluateLocalLight(uint shadowId, LightData light, vec3 N, vec3 V, vec3 worldPos, vec3 baseColor, float metallic, float roughness)
{
    const vec3 toLight = light.positionOrDirection - worldPos;
#if defined(MGIP_COMPACT_RASTER) || defined(HMOBILE_APPLE_TILE)
    const float distSq = dot(toLight,toLight);
    if(distSq >= light.range*light.range || distSq <= 1e-8 || dot(N,toLight) <= 0.0)
        return vec3(0.0);
    const vec3 L = toLight * rsqrt(distSq);
    const float invDistanceSq = rcp(max(distSq,0.01));
    const float ratioSq = distSq / max(light.range*light.range,1e-8);
    const float attenuation = saturate(1.0-ratioSq*ratioSq);
    const float rangeAttenuation = attenuation*attenuation;
#else
    const float distanceToLight = length(toLight);
    if(distanceToLight <= 0.0001 || distanceToLight >= light.range)
    {
        return vec3(0.0);
    }

    const vec3 L = toLight / distanceToLight;
    const float invDistanceSq = 1.0 / max(distanceToLight * distanceToLight, 0.01);
    // 标准 windowed inverse-square 衰减（UE/Frostbite）：window = (1-(d/r)^4)^2。
    // 旧公式额外乘 range²（range=100 时放大 10000 倍），把掠射面 NdotL 逐帧翻转
    // 放大成满幅 HDR 闪光（残余高光闪烁根因）；强度应只由 intensity 控制。
    const float distanceRatio = distanceToLight / max(light.range, 0.0001);
    const float rangeAttenuation = pow(saturate(1.0 - pow(distanceRatio, 4.0)), 2.0);
#endif
    float spotAttenuation = 1.0;
    if(light.lightType == LLightTypeSpot)
    {
        const vec3 spotDirection = normalize(light.spotDirection);
        const float innerCos = cos(light.spotInnerAngle);
        const float outerCos = cos(light.spotOuterAngle);
        const float spotCos = dot(spotDirection, -L);
        if(spotCos <= outerCos) return vec3(0.0);
        spotAttenuation = smoothstep(outerCos, innerCos, spotCos);
    }

    const vec3 radiance = light.color * light.intensity * invDistanceSq * rangeAttenuation * spotAttenuation;
#ifdef HMOBILE_CINEMATIC
    float vis=bistroLightVisibility(shadowId,light.positionOrDirection,worldPos,N);
    // Integrate the projected disk of a small spherical lamp. Equal-area
    // samples share the centre shadow; preserve total power as radius changes.
    if(distSq<16. && vis>.08 && roughness<.42)
    {
        float3 tangent=normalize(cross(L,abs(L.y)<.95 ? float3(0,1,0) : float3(1,0,0)));
        float3 bitangent=cross(L,tangent);
        float radius=light.lightType==LLightTypeSpot ? .095 : .055;
        float3 sum=0;
        [unroll] for(int i=0;i<4;i++)
        {
            float a=2.399963*i;
            float3 offset=(cos(a)*tangent+sin(a)*bitangent)*radius*sqrt((i+.5)/4.);
            sum+=evaluateDirectBRDF(N,V,normalize(toLight+offset),radiance,baseColor,metallic,roughness);
        }
        return vis*lerp(sum/4.,evaluateDirectBRDF(N,V,L,radiance,baseColor,metallic,roughness),
                        smoothstep(9.,16.,distSq));
    }
    return vis*evaluateDirectBRDF(N,V,L,radiance,baseColor,metallic,roughness);
#else
    return evaluateDirectBRDF(N, V, L, radiance, baseColor, metallic, roughness);
#endif
}

vec3 evaluatePointLight(uint lightIndex, vec3 N, vec3 V, vec3 worldPos, vec3 baseColor, float metallic, float roughness)
{
    return evaluateLocalLight(lightIndex, unpackLocalLight(pointLightBuffer[lightIndex]), N, V, worldPos, baseColor, metallic, roughness);
}

vec3 evaluateSpotLight(uint lightIndex, vec3 N, vec3 V, vec3 worldPos, vec3 baseColor, float metallic, float roughness)
{
    return evaluateLocalLight(uint(clusteredLight.clusterZAndLightInfo.z) + lightIndex, unpackLocalLight(spotLightBuffer[lightIndex]), N, V, worldPos, baseColor, metallic, roughness);
}

vec3 evaluateFlaxEmissiveAreaLights(
    vec3 N, vec3 V, vec3 worldPos, vec3 baseColor, float metallic, float roughness)
{
    vec3 result = vec3(0.0);
    uint sourceCount = min(lighting.light.ddgiFlaxRadianceSourceParams.x,
                           uint(LFlaxDDGIMaxRadianceSources));
    for(uint sourceIndex = 0u; sourceIndex < sourceCount; ++sourceIndex)
    {
        FlaxDDGIRadianceSource source = lighting.light.ddgiFlaxRadianceSources[sourceIndex];
        if(uint(source.colorAndType.w + 0.5) != LFlaxRadianceSourceEmissive
            || flaxPointOnEmissiveSource(source, worldPos, 0.02))
            continue;

        for(uint sampleIndex = 0u; sampleIndex < kFlaxEmissiveSampleCount; ++sampleIndex)
        {
            float3 L;
            float distanceToLight;
            float3 sampleRadiance = flaxEmissiveSampleRadiance(
                source, worldPos, sampleIndex, L, distanceToLight);
            result += evaluateDirectBRDF(
                N, V, L, sampleRadiance, baseColor, metallic, roughness);
        }
    }
    return result;
}

vec3 evaluatePointLightsCoarse(float2 uv, vec3 N, vec3 V, vec3 worldPos, vec3 baseColor, float metallic, float roughness)
{
    // Direct fallback when a cluster overflows or clustered lighting is disabled
    // (legacy Coarse XY light-culling pass has been removed).
    vec3 accumulated = vec3(0.0);
    const uint pointLightCount = uint(clusteredLight.clusterZAndLightInfo.z);
    const uint spotLightCount = uint(clusteredLight.clusterZAndLightInfo.w);

    for(uint lightIndex = 0; lightIndex < pointLightCount; ++lightIndex)
    {
        accumulated += evaluatePointLight(lightIndex, N, V, worldPos, baseColor, metallic, roughness);
    }
    for(uint lightIndex = 0; lightIndex < spotLightCount; ++lightIndex)
    {
        accumulated += evaluateSpotLight(lightIndex, N, V, worldPos, baseColor, metallic, roughness);
    }

    return accumulated;
}

uint computeClusterId(float2 uv, float viewDepth)
{
    const uint clusterCountX = max(uint(clusteredLight.screenSizeAndClusterInfo.z), 1u);
    const uint clusterCountY = max(uint(clusteredLight.screenSizeAndClusterInfo.w), 1u);
    const uint clusterCountZ = max(uint(clusteredLight.clusterZAndLightInfo.x), 1u);
    const uint clusterX = min(uint(uv.x * float(clusterCountX)), clusterCountX - 1u);
    const uint clusterY = min(uint(uv.y * float(clusterCountY)), clusterCountY - 1u);
    const float nearZ = max(clusteredLight.clipInfo.x, 1.0e-4);
    const float farZ = max(clusteredLight.clipInfo.y, nearZ + 1.0e-3);
    const float normalizedDepth = saturate((viewDepth - nearZ) / max(farZ - nearZ, 1.0e-3));
#ifdef HMOBILE_APPLE_TILE
    const float sliceT = pow(normalizedDepth, 1.0 / 3.0);
#else
    const float sliceT = normalizedDepth;
#endif
    const uint clusterZ = min(uint(sliceT * float(clusterCountZ)), clusterCountZ - 1u);
    return clusterX + clusterY * clusterCountX + clusterZ * clusterCountX * clusterCountY;
}

vec3 evaluatePointLightsClustered(float2 uv, float viewDepth, vec3 N, vec3 V, vec3 worldPos, vec3 baseColor, float metallic, float roughness)
{
    const uint clusterId = computeClusterId(uv, viewDepth);
    const uint packedCount = clusterLightCounts[clusterId];
    if((packedCount & LClusterOverflowBit) != 0u)
    {
        return evaluatePointLightsCoarse(uv, N, V, worldPos, baseColor, metallic, roughness);
    }

    const uint lightCount = min(packedCount & LClusterCountMask, LMaxLightsPerCluster);
    const uint baseIndex = clusterId * LMaxLightsPerCluster;
    vec3 accumulated = vec3(0.0);

    for(uint i = 0; i < lightCount; ++i)
    {
        const uint packedLightIndex = clusterLightIndices[baseIndex + i];
        const uint lightIndex = packedLightIndex & LClusterLightIndexMask;
        accumulated += (packedLightIndex & LClusterLightTypeSpotBit) != 0u
            ? evaluateSpotLight(lightIndex, N, V, worldPos, baseColor, metallic, roughness)
            : evaluatePointLight(lightIndex, N, V, worldPos, baseColor, metallic, roughness);
    }

    return accumulated;
}

vec3 evaluatePointLights(float2 uv, float viewDepth, vec3 N, vec3 V, vec3 worldPos, vec3 baseColor, float metallic, float roughness)
{
    if(lightCoarseCulling.debugInfo.w > 0.5)
    {
        return evaluatePointLightsClustered(uv, viewDepth, N, V, worldPos, baseColor, metallic, roughness);
    }

    return evaluatePointLightsCoarse(uv, N, V, worldPos, baseColor, metallic, roughness);
}

vec3 evaluatePointLights(float2 uv, vec3 N, vec3 V, vec3 worldPos, vec3 baseColor, float metallic, float roughness)
{
    return evaluatePointLights(uv, computeViewDepth(worldPos), N, V, worldPos, baseColor, metallic, roughness);
}

float3 computeClusterHeatmap(float2 uv, float viewDepth, float3 baseColor)
{
    const uint clusterId = computeClusterId(uv, viewDepth);
    const uint packedCount = clusterLightCounts[clusterId];
    const uint count = packedCount & LClusterCountMask;
    const bool overflow = (packedCount & LClusterOverflowBit) != 0u;
    const float t = saturate(float(count) / float(LMaxLightsPerCluster));
    const float3 heat = overflow && lightCoarseCulling.debugInfo.z > 0.5
        ? float3(1.0, 0.0, 0.8)
        : float3(t, 0.25, 1.0 - t);
    return lerp(baseColor * 0.25, heat, 0.75);
}

// ---- Flax DDGI sampling (FGI-061) ----
// Gated by ddgiFlaxEnabledAndCascades.x > 0.5.

// Reconstruct FlaxDDGIData from LightParams packed fields for the sampling helper.
FlaxDDGIData buildFlaxDDGIData(LightingUniforms lighting)
{
    FlaxDDGIData ddgi = {};
#ifndef FLAX_TILE_LIGHTING_GRID
    ddgi.probesOriginAndSpacing = lighting.light.ddgiFlaxOriginAndSpacing;
    ddgi.blendOrigin = lighting.light.ddgiFlaxBlendOrigin;
    ddgi.probesScrollOffsets = lighting.light.ddgiFlaxScrollOffsets;
#endif
    ddgi.probesCounts = uint4(
        lighting.light.ddgiFlaxCountsAndRays.xyz,
        uint(lighting.light.ddgiFlaxEnabledAndCascades.y));
    ddgi.irradianceGamma = lighting.light.ddgiFlaxGammaWeightMaxDist.x;
    ddgi.probeHistoryWeight = lighting.light.ddgiFlaxGammaWeightMaxDist.y;
    ddgi.rayMaxDistance = lighting.light.ddgiFlaxGammaWeightMaxDist.z;
    ddgi.indirectLightingIntensity = lighting.light.ddgiFlaxGammaWeightMaxDist.w;
    ddgi.viewPos = float4(
        lighting.light.ddgiFlaxBlendOrigin[0].xyz,
        lighting.light.ddgiFlaxCountsAndRays.w);
    ddgi.fallbackIrradiance = lighting.light.ddgiFlaxFallbackIrradiance;
    return ddgi;
}

bool flaxDDGIEnabled()
{
#ifdef HMOBILE_APPLE_TILE
    // Profile only the resolve cost. Probe updates remain on in this diagnostic view.
    if (!productionLighting && lighting.light.iblDebugInfo.x == 18.0) return false;
#endif
    return lighting.light.ddgiFlaxEnabledAndCascades.x > 0.5
        && lighting.light.ddgiFlaxEnabledAndCascades.y > 0.0
        && lighting.light.ddgiFlaxEnabledAndCascades.z > 0.5;
}

uint flaxGIDebugMode()
{
    return uint(max(lighting.light.ddgiParams2.y, 0.0) + 0.5);
}

float flaxGIDebugScale()
{
    return max(lighting.light.ddgiParams2.z, 0.0);
}

DDGISampleVolume buildSharedDDGISampleVolume()
{
    DDGISampleVolume volume;
    volume.gridOrigin = lighting.light.ddgiOriginAndSpacing.xyz;
    volume.probeSpacing = lighting.light.ddgiOriginAndSpacing.w;
    volume.probeCounts = int3(lighting.light.ddgiGridDimsAndEnabled.xyz);
    volume.normalBias = lighting.light.ddgiParams0.z;
    volume.ddgiGamma = lighting.light.ddgiParams0.y;
    volume.irradianceSideLength = int(lighting.light.ddgiParams0.w);
    volume.irradianceAtlasSize = int2(lighting.light.ddgiParams1.yz);
    volume.depthSideLength = int(lighting.light.ddgiParams1.x);
    volume.depthAtlasSize = int2(int(lighting.light.ddgiParams1.w), int(lighting.light.ddgiParams2.x));
#ifndef MGIP_COMPACT_RASTER
    volume.probePositionAddress = lighting.light.ddgiProbePositionAddress;
#endif
    return volume;
}

// Fade to the environment over the last cell of the outer scrolling grid.
// The lookup uses the same biased position as sampleFlaxDDGIIrradiance.
float hardwareProbeWeight(vec3 worldPos, vec3 N, vec3 V)
{
    uint outer = uint(lighting.light.ddgiFlaxEnabledAndCascades.y) - 1u;
    float spacing = lighting.light.ddgiFlaxOriginAndSpacing[outer].w;
    vec3 extent = float3(lighting.light.ddgiFlaxCountsAndRays.xyz - 1u) * (spacing * 0.5);
    vec3 position = worldPos + N * lighting.light.ddgiFlaxFallbackIrradiance.w
                             + V * lighting.light.ddgiFlaxEnabledAndCascades.w;
    vec3 edge = extent - abs(position - lighting.light.ddgiFlaxBlendOrigin[outer].xyz);
    return saturate(min(min(edge.x, edge.y), edge.z) / spacing)
        * saturate(lighting.light.ddgiParams0.x);
}

#if defined(HMOBILE_CINEMATIC) && defined(FLAX_TILE_LIGHTING_GRID)
// For the mobile layout each half extent is at least two cells. Once a
// point is inside a cascade, it is at least one full cell inside the next.
// Thus only the first containing grid and its immediate parent can contribute.
float mobileProbeBlend(float3 delta, out uint first)
{
    float horizontal = max(delta.x, delta.z);
    float span = max(horizontal, delta.y * 2.0);
    first = uint(span > 6.0) + uint(span > 12.0) + uint(span > 24.0) + uint(span > 48.0);
    float spacing = 1.5 * float(1u << first);
    float edge = min(4.0 * spacing - horizontal, 2.0 * spacing - delta.y);
    float weight = first >= 3u ? 1.0 : saturate(edge / spacing);
    if (weight <= 1.e-6)
    {
        ++first;
        weight = 1.0;
    }
    return weight;
}

float3 mobileProbeIrradiance(FlaxDDGIData grid, float3 world, float3 N, float3 V,
                             float normalBias, float viewBias)
{
    grid.probesCounts = uint4(9, 5, 9, 4);
    grid.irradianceGamma = 5.0;
    float3 n = length(N) > .0001 ? normalize(N) : float3(0,1,0);
    float3 v = length(V) > .0001 ? normalize(V) : n;
    float3 biased = world + n * normalBias + v * viewBias;
    uint first;
    float weight = mobileProbeBlend(abs(biased - flaxBlendOrigin(grid, 0u).xyz), first);
    float3 value = grid.fallbackIrradiance.rgb;
    if (first < 4u)
    {
        value = 0.0;
        uint end = first + (1.0 - weight > 1.e-6 ? 2u : 1u);
        [loop] for (uint c = first; c < end; ++c)
        {
            float scale = float(1u << c);
            float3 position = world + n * (normalBias * scale) + v * (viewBias * scale);
            float3 radiance = sampleFlaxDDGIIrradianceCascade(grid,
                getBindlessTexture(kFlaxDDGIProbesDataIndex),
                getBindlessTexture(kFlaxDDGIProbesDistanceIndex),
                getBindlessTexture(kFlaxDDGIProbesIrradianceIndex),
                world, n, c, 1.5 * scale, position, false);
            value += radiance * (c == first ? weight : 1.0 - weight);
        }
    }
    return value * grid.indirectLightingIntensity;
}
#endif

// Flax-style DDGI irradiance evaluation (FGI-061).
// Uses the Flax-specific ProbesData, ProbesDistance, and ProbesIrradiance
// textures bound at bindless indices 23-25. These are populated by the
// FlaxDDGIPass classify/trace/update pipeline.
vec3 evaluateFlaxDDGIIrradiance(
#ifdef HMOBILE_APPLE_TILE
    __constref
#endif
    FlaxDDGIData ddgi, vec3 worldPos, vec3 N, vec3 Wo, uint debugView = 0u)
{
    float normalBias = lighting.light.ddgiFlaxFallbackIrradiance.w;
    float viewBias = lighting.light.ddgiFlaxEnabledAndCascades.w;
    // A mobile grid has only two vertical cells on either side. Reserve
    // the central cell for the fine grid instead of blending over both.
    float cascadeBlendDist = lighting.light.ddgiFlaxRadianceSourceParams.y != 0u
        ? 1.0 : kDDGICascadeBlendSize;

#if defined(HMOBILE_CINEMATIC) && defined(FLAX_TILE_LIGHTING_GRID)
    // HMobilePipeline configures the shared-centre grid. Other resolutions,
    // spacings, gamma values and debug views retain the general sampler.
    if (productionLighting && debugView == 0u && cascadeBlendDist == 1.0 &&
        all(ddgi.probesCounts == uint4(9,5,9,4)) && ddgi.irradianceGamma == 5.0 &&
        flaxOriginAndSpacing(ddgi, 0u).w == 1.5)
        return mobileProbeIrradiance(ddgi, worldPos, N, Wo, normalBias, viewBias);
#endif
    return sampleFlaxDDGIIrradiance(
        ddgi,
        getBindlessTexture(kFlaxDDGIProbesDataIndex),
        getBindlessTexture(kFlaxDDGIProbesDistanceIndex),
        getBindlessTexture(kFlaxDDGIProbesIrradianceIndex),
        worldPos, N, Wo, normalBias, viewBias,
        cascadeBlendDist, debugView);
}

vec3 evaluateFlaxDDGIIrradiance(vec3 worldPos, vec3 N, vec3 Wo, uint debugView = 0u)
{
    return evaluateFlaxDDGIIrradiance(buildFlaxDDGIData(lighting), worldPos, N, Wo, debugView);
}

vec3 hardwareProbeDebug(vec3 worldPos, vec3 N, vec3 V, uint mode)
{
    if (!flaxDDGIEnabled() || lighting.light.ddgiFlaxRadianceSourceParams.y == 0u)
        return vec3(0.0);
    float weight = hardwareProbeWeight(worldPos, N, V);
    vec3 value = evaluateFlaxDDGIIrradiance(worldPos, N, V, mode);
    if (mode == 13u) return lerp(vec3(1.0), value, weight);
    return value * weight * (mode == 11u ? 1.0 / PI : 1.0);
}

// RTGI gate: reuses the reserved ddgiParams2.w flag. When set, the indirect
// diffuse term comes from the ray-traced screen-space irradiance texture and the
// probe pipelines are bypassed entirely.
bool rtgiEnabled()
{
#ifdef HMOBILE_APPLE_TILE
    // The iOS probe-only tile graph never submits the full-resolution RTGI passes.
    return false;
#else
    return lighting.light.ddgiParams2.w > 0.5;
#endif
}

vec3 sampleRTGIIrradiance(vec2 uv)
{
    return max(getBindlessTexture(kRTGIIrradianceIndex).SampleLevel(uv, 0.0).rgb, float3(0.0, 0.0, 0.0));
}

// T6.3: RTGI debug views. 1=diffuse raw, 2=diffuse resolved, 3=reflection raw,
// 4=reflection resolved, 5=history length, 6=hit distance. Scalar fields are
// normalized to a 0..1 grayscale for display.
vec3 evaluateRTGIDebugView(int view, vec2 uv)
{
    if(view == 1) return getBindlessTexture(kRTGIDiffuseRawDebugIndex).SampleLevel(uv, 0.0).rgb;
    if(view == 2) return getBindlessTexture(kRTGIIrradianceIndex).SampleLevel(uv, 0.0).rgb;
    if(view == 3) return getBindlessTexture(kRTReflectionRawDebugIndex).SampleLevel(uv, 0.0).rgb;
    if(view == 4) return getBindlessTexture(kRTReflectionIndex).SampleLevel(uv, 0.0).rgb;
    if(view == 5)
    {
        float h = getBindlessTexture(kRTGIDiffuseHistoryDebugIndex).SampleLevel(uv, 0.0).a;
        return vec3(saturate(h / 32.0));
    }
    if(view == 6)
    {
        float d = getBindlessTexture(kRTGIDiffuseRawDebugIndex).SampleLevel(uv, 0.0).a;
        return vec3(saturate(d / 30.0));
    }
    // 7 / 8: white / coloured furnace inspection, displayed as E / PI so a correct result is
    // exactly 1.0 on every lit surface (white furnace) and exactly (1, 0.25, 0.25) for the
    // tinted one. Any deviation is an energy or albedo-propagation error.
    if(view == 7 || view == 8)
    {
        return max(sampleRTGIIrradiance(uv) * (1.0 / PI), vec3(0.0));
    }
    return vec3(0.0);
}

// evaluateEnvironmentIBL now accepts an SSR sample (float4: rgb=radiance, a=confidence).
// Where confidence > 0, the SSR radiance replaces the prefiltered IBL specular radiance
// while keeping the same BRDF weight -- preventing the double-count that occurred when SSR
// was added on top of the full IBL specular term.  Confidence == 0 falls back to IBL
// seamlessly, providing automatic hole-filling with energy-conserving blending.
vec3 evaluateEnvironmentIBL(vec3 worldPos, vec3 N, vec3 V, vec3 baseColor, float metallic, float roughness, float ao, float4 ssr, float2 rtgiUv
#ifdef HMOBILE_QUAD_DIFFUSE
    , float3 quadDiffuse = float3(0.0)
#endif
    )
{
    const uint ddgiDebugMode = productionLighting ? 0u : flaxGIDebugMode();
    if(ddgiDebugMode != 0u)
    {
        const float debugScale = max(flaxGIDebugScale(), 0.001);
        if(ddgiDebugMode == 4u)
        {
            if(flaxDDGIEnabled())
            {
                return float3(0.0, 1.0, 0.0);
            }
            return float3(1.0, 0.0, 0.0);
        }

        if(!flaxDDGIEnabled())
        {
            return float3(1.0, 0.0, 1.0);
        }

        const vec3 ddgiIrradiance = evaluateFlaxDDGIIrradiance(worldPos, N, V);
        if(ddgiDebugMode == 3u)
        {
            return ddgiIrradiance * baseColor / PI * debugScale;
        }
        return ddgiIrradiance * debugScale;
    }

    if(rtgiEnabled())
    {
        const vec3 F0rtgi = lerp(vec3(0.04, 0.04, 0.04), baseColor, metallic);
        const float NdotVrtgi = max(dot(N, V), 0.001);
        const vec3 Frtgi = Fresnel_Schlick_Roughness(NdotVrtgi, F0rtgi, roughness);
        const vec3 kDrtgi = (1.0 - Frtgi) * (1.0 - metallic);
        // The traced rays already account for occlusion, so GTAO must not be
        // applied again. The `ao` parameter is materialAO * GTAO when indirectLightingLifecycle is
        // on; re-read only the baked material AO from gbuffer1.a here.
        const float rtgiMaterialAO = saturate(
            getBindlessTexture(kGBufferPackedNormalMaterialIndex).SampleLevel(rtgiUv, 0.0).a);
        vec3 rtgiDiffuse = kDrtgi * sampleRTGIIrradiance(rtgiUv) * baseColor / PI * rtgiMaterialAO;
        // 1.B Pure HWRT Reflection: traced specular replaces SSR/IBL specular on glossy
        // pixels; rough untraced pixels (a < 0) use the already-occluded RTGI irradiance / PI
        // as rough specular lobe radiance (prevents outdoor sky leaking onto shadowed interiors).
        const vec4 Rrt = getBindlessTexture(kRTReflectionIndex).SampleLevel(rtgiUv, 0.0);
        vec3 Lspec;
        if(Rrt.a < 0.0)
        {
            Lspec = sampleRTGIIrradiance(rtgiUv) / PI;
        }
        else
        {
            Lspec = Rrt.rgb;
        }
        const vec2 envBRDFrtgi = approximateEnvironmentBRDF(NdotVrtgi, roughness);
        // Traced pixels already carry the exact per-sample weight F(VdotH)*G2/G1, folded in by
        // rt_reflection_trace / intro_indirect_pt, so they compose with unit weight. The split-sum
        // F0*A+B is the *average* of that factor and is only valid against a prefiltered environment:
        // Monte-Carlo integration of the true directional albedo (verification.md, "specular weight
        // ground truth") shows the fit is 3.6x low at (NdotV 0.15, roughness 0.8). It stays for the
        // untraced fallback, where Lspec is the RTGI irradiance rather than a traced radiance.
        const vec3 rtgiSpecular = (Rrt.a < 0.0)
            ? Lspec * (F0rtgi * envBRDFrtgi.x + envBRDFrtgi.y)
            : Lspec;
        return rtgiDiffuse + rtgiSpecular;
    }

    const bool useHardwareProbes = lighting.light.ddgiFlaxRadianceSourceParams.y != 0u;
    const bool useIBL = lighting.light.iblParams.x > 0.5 && lighting.light.iblParams.w > 0.5;
    if (!useIBL)
    {
        const vec3 ambientTerm = lighting.light.ambientColorAndTexelSize.rgb * baseColor * ao;
        if (flaxDDGIEnabled())
        {
            const vec3 ddgiDiffuse = evaluateFlaxDDGIIrradiance(worldPos, N, V) * baseColor / PI * ao;
            if (useHardwareProbes)
                // Both sides of the coverage fade are diffuse. Applying the
                // material only to probes gives distant metals a diffuse glow.
                return lerp(ambientTerm, ddgiDiffuse, hardwareProbeWeight(worldPos, N, V)) * (1.0 - metallic);
            return lerp(ambientTerm, ddgiDiffuse, saturate(lighting.light.ddgiParams0.x));
        }
        return ambientTerm;
    }

    const float intensity = lighting.light.iblParams.y;
    const float maxMip = max(lighting.light.iblParams.z, 0.0);
    const vec3 F0 = lerp(vec3(0.04, 0.04, 0.04), baseColor, metallic);
    const float NdotV = max(dot(N, V), 0.001);
    const vec3 F = Fresnel_Schlick_Roughness(NdotV, F0, roughness);
    const vec3 kD = (1.0 - F) * (1.0 - metallic);
    const vec3 R = reflect(-V, N);
#ifdef HMOBILE_APPLE_TILE
    float probeCoverage = 0.0;
    if (useHardwareProbes && flaxDDGIEnabled())
        probeCoverage = hardwareProbeWeight(worldPos, N, V);
#endif
    vec3 diffuse;
    vec3 specular;
    vec3 unoccludedReflIrradiance = vec3(0.0, 0.0, 0.0);
    vec2 specEnvBRDF = vec2(0.0, 0.0);
#ifdef GPU_DRIVEN_SPLIT_SUM_IBL
    const bool useSplitSumIBL = lighting.light.iblDebugInfo.y > 0.5;
    if(useSplitSumIBL)
    {
#ifdef HMOBILE_APPLE_TILE
        // At full coverage the diffuse sky has zero weight. The same holds
        // for specular sky when the rough probe blend below reaches one.
        // The irradiance cube has a single mip, so use explicit LOD in branches.
        specEnvBRDF = iblBrdfLut.Sample(float2(NdotV, roughness)).rg;
        vec3 irradiance = vec3(0.0);
        vec3 prefiltered = vec3(0.0);
        if (probeCoverage < 1.0)
            irradiance = max(iblIrradianceMap.SampleLevel(N, 0.0).rgb, 0.0);
        if (probeCoverage < 1.0 || roughness < 0.68 || ssr.a > 0.0)
        {
            prefiltered = max(iblPrefilteredMap.SampleLevel(R, roughness * maxMip).rgb, 0.0);
            unoccludedReflIrradiance = max(iblIrradianceMap.SampleLevel(R, 0.0).rgb, 0.0);
        }
#else
        const vec3 irradiance = max(iblIrradianceMap.Sample(N).rgb, 0.0);
        const vec3 prefiltered = max(iblPrefilteredMap.SampleLevel(R, roughness * maxMip).rgb, 0.0);
        specEnvBRDF = iblBrdfLut.Sample(float2(NdotV, roughness)).rg;
        unoccludedReflIrradiance = max(iblIrradianceMap.Sample(R).rgb, 0.0);
#endif
        diffuse = kD * irradiance * baseColor / PI;
#ifdef HMOBILE_CINEMATIC
        if (roughness < .68)
            prefiltered=bistroProbe(worldPos,R,roughness,prefiltered);
#endif
        // Blend SSR radiance into the specular term at the same BRDF weight, replacing the
        // prefiltered env sample where SSR confidence is high.
        const vec3 ssrRadiance = lerp(prefiltered, ssr.rgb, saturate(ssr.a));
        specular = ssrRadiance * (F0 * specEnvBRDF.x + specEnvBRDF.y);
    }
    else
#endif
    {
        specEnvBRDF = approximateEnvironmentBRDF(NdotV, roughness);
        const vec3 irradiance = sampleEquirectEnvironment(N, maxMip);
        const vec3 prefiltered = sampleEquirectEnvironment(R, roughness * maxMip);
        unoccludedReflIrradiance = sampleEquirectEnvironment(R, maxMip);
        diffuse = kD * irradiance * baseColor / PI;
        // Same SSR blend for the equirect path.
        const vec3 ssrRadiance = lerp(prefiltered, ssr.rgb, saturate(ssr.a));
        specular = ssrRadiance * (F * specEnvBRDF.x + specEnvBRDF.y) * kEquirectSpecularFallbackWeight;
    }

    diffuse *= intensity;
    vec3 finalSpecular = specular * intensity;
#ifdef HMOBILE_APPLE_TILE
    if (flaxDDGIEnabled() && (!useHardwareProbes || probeCoverage > 0.0))
#else
    if (flaxDDGIEnabled())
#endif
    {
        // Hardware probes already applied sky intensity to misses. Scaling
        // again would also dim light bounced from lamps and emitters.
        // Share the grid snapshot, but retain direction-specific probe bias and visibility.
        FlaxDDGIData grid = buildFlaxDDGIData(lighting);
#ifdef HMOBILE_QUAD_DIFFUSE
        const vec3 ddgiIrradiance = productionLighting ? quadDiffuse :
            evaluateFlaxDDGIIrradiance(grid, worldPos, N, V);
#else
        const vec3 ddgiIrradiance = evaluateFlaxDDGIIrradiance(grid, worldPos, N, V);
#endif
        vec3 bounced = kD * ddgiIrradiance * baseColor / PI;
        float weight = saturate(lighting.light.ddgiParams0.x);
        if (useHardwareProbes)
        {
#ifdef HMOBILE_APPLE_TILE
            weight = probeCoverage;
#else
            weight = hardwareProbeWeight(worldPos, N, V);
#endif
            // Evaluate DDGI along the reflection vector R (matched to unoccludedReflIrradiance(R))
            // so upward-tilted windows reflecting open sky retain full sky visibility while
            // canyon-facing windows/glass reflecting shaded buildings are physically occluded.
            const vec3 ddgiReflIrradiance = evaluateFlaxDDGIIrradiance(grid, worldPos, R, V);
            const float specAO = saturate(pow(NdotV + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao);
            const float skyReflLum = max(luminance(unoccludedReflIrradiance * intensity), 1.0e-4);
            const float macroReflVis = saturate(luminance(ddgiReflIrradiance) / skyReflLum);
            const float glossyOcc = lerp(1.0, min(specAO, macroReflVis), weight * (1.0 - saturate(ssr.a)));
            const float roughSpecBlend = smoothstep(0.20, 0.68, roughness) * (1.0 - saturate(ssr.a)) * weight;
            const vec3 ddgiRoughSpec = (ddgiReflIrradiance / PI) * (F0 * specEnvBRDF.x + specEnvBRDF.y);
            finalSpecular = lerp(finalSpecular * glossyOcc, ddgiRoughSpec, roughSpecBlend);
        }
        else
        {
            bounced *= intensity;
        }
        diffuse = lerp(diffuse, bounced, weight);
    }

    const uint debugMode = productionLighting ? 0u : uint(lighting.light.iblDebugInfo.x);
    if(debugMode == 1u)
    {
        return diffuse * ao;
    }
    if(debugMode == 2u)
    {
        // Debug mode 2 visualises specular, which now includes the SSR blend result.
        return finalSpecular;
    }
    if(debugMode == 3u)
    {
        return lighting.light.ambientColorAndTexelSize.rgb * baseColor * ao;
    }
    if(debugMode == 4u)
    {
        return sampleEquirectEnvironment(N, 0.0) * intensity;
    }

#ifdef HMOBILE_CINEMATIC
    // Reserve the glossy share for the post-forward ray pass. Keep diffuse
    // and direct highlights even on very smooth surfaces.
    if(lighting.light.iblDebugInfo.z>.5)
        finalSpecular*=1.-.88*(1.-smoothstep(.18,.40,roughness));
#endif
    return diffuse * ao + finalSpecular;
}

// Sharpness of the depth weight used by the SSR upsample, in inverse view-space
// metres: taps whose linear depth differs from the shaded pixel by ~0.25 m are
// down-weighted to ~e^-1, suppressing reflection bleed across silhouettes.
STATIC_CONST float kSSRUpsampleDepthSharpness = 4.0;

// Convert a reversed-Z NDC depth to positive view-space distance.  Identical
// derivation to ssr_trace.slang's extractNear/linearizeDepth pair: for the
// engine's reversed-Z projection, near = b / (a + 1) with a = projection[2][2]
// and b = projection[2][3] (GLM [col][row] mapped to Slang row-major), and
// linearZ = near / ndcDepth.
float linearizeViewZ(float ndcDepth)
{
    const float a = camera.projection[2][2];
    const float b = camera.projection[2][3];
    if(abs(camera.projection[3][3] - 1.0) < 1.0e-5)
    {
        return abs(a) > 1.0e-5 ? abs((b - ndcDepth) / a) : 0.0;
    }
    const float denom = a + 1.0;
    const float near = abs(denom) > 1.0e-5 ? abs(b / denom) : 0.1;
    return near / max(ndcDepth, 1.0e-7);
}

// Returns float4(ssrColor * F * fade, confidence).  confidence == 0 when SSR is disabled
// or no hit was found, allowing evaluateEnvironmentIBL to fall back cleanly to pure IBL.
float4 evaluateSSR(float2 uv, vec3 N, vec3 V, vec3 baseColor, float metallic, float roughness)
{
    // RTGI replaces SSR with traced reflections (T3.2).
    if(rtgiEnabled())
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    if(lighting.light.indirectLightingLifecycleInfo.y <= 0.5 || roughness > 0.72)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // Depth-aware 4-tap upsample of the half-res SSR texture.  The full-res depth at
    // the shaded pixel is the reference; each half-res tap is compared against the
    // full-res depth at its own 2x2 block centre (fullCoord = halfCoord * 2 + 1, the
    // same half->full mapping used by gtao and ssr_trace).
    const uint depthWidth = uint(lightCoarseCulling.screenTileInfo.x);
    const uint depthHeight = uint(lightCoarseCulling.screenTileInfo.y);
    const uint ssrWidth = max((depthWidth + 1u) / 2u, 1u);
    const uint ssrHeight = max((depthHeight + 1u) / 2u, 1u);
    const int2 ssrMaxCoord   = int2(int(ssrWidth) - 1, int(ssrHeight) - 1);
    const int2 depthMaxCoord = int2(int(depthWidth) - 1, int(depthHeight) - 1);

    const float refNdc = getBindlessTexture(kGBufferDepthIndex).SampleLevel(uv, 0.0).r;
    const float refViewZ = linearizeViewZ(max(refNdc, 1.0e-7));

    // Bilinear footprint in half-res texel space.
    const float2 texelPos = uv * float2(ssrWidth, ssrHeight) - 0.5;
    const float2 baseTexel = floor(texelPos);
    const float2 lerpW = texelPos - baseTexel;
    const int2 baseCoord = int2(baseTexel);

    const int2 centerCoord = clamp(int2(texelPos + 0.5), int2(0, 0), ssrMaxCoord);
    const float4 centerTap = combinedTextureLoad(getBindlessTexture(kSSRTextureIndex), int3(centerCoord, 0));

    float4 sum = float4(0.0);
    float weightSum = 0.0;
    [unroll]
    for(int i = 0; i < 4; ++i)
    {
        const int2 offset = int2(i & 1, i >> 1);
        const int2 tapCoord = clamp(baseCoord + offset, int2(0, 0), ssrMaxCoord);
        const float4 tap = combinedTextureLoad(getBindlessTexture(kSSRTextureIndex), int3(tapCoord, 0));
        const int2 tapFullCoord = clamp(tapCoord * 2 + int2(1, 1), int2(0, 0), depthMaxCoord);
        const float tapNdc = combinedTextureLoad(getBindlessTexture(kGBufferDepthIndex), int3(tapFullCoord, 0)).r;
        const float tapViewZ = linearizeViewZ(max(tapNdc, 1.0e-7));
        const float bilinearWeight = (offset.x == 1 ? lerpW.x : 1.0 - lerpW.x)
                                   * (offset.y == 1 ? lerpW.y : 1.0 - lerpW.y);
        const float depthWeight = exp(-abs(refViewZ - tapViewZ) * kSSRUpsampleDepthSharpness);
        const float weight = bilinearWeight * depthWeight;
        sum += tap * weight;
        weightSum += weight;
    }
    // If every tap was rejected by the depth weight, fall back to the centre tap so
    // thin features never produce a hard zero where the raw SSR still had a hit.
    const float4 ssrSample = weightSum > 1.0e-5 ? sum / weightSum : centerTap;

    const vec3 F0 = lerp(vec3(0.04, 0.04, 0.04), baseColor, metallic);
    const vec3 F = Fresnel_Schlick_Roughness(max(dot(N, V), 0.001), F0, roughness);
    const float roughnessFade = saturate(1.0 - roughness / 0.72);
    const float confidence = saturate(ssrSample.a) * roughnessFade;
    return float4(ssrSample.rgb * F, confidence);
}

vec3 toneMapACES(vec3 color)
{
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    color = saturate((color * (a * color + b)) / (color * (c * color + d) + e));
    return pow(color, vec3(1.0 / 2.2, 1.0 / 2.2, 1.0 / 2.2));
}

vec3 agxDefaultContrastApprox(vec3 x)
{
    vec3 x2 = x * x;
    vec3 x4 = x2 * x2;
    return 15.5 * x4 * x2
         - 40.14 * x4 * x
         + 31.96 * x4
         - 6.868 * x2 * x
         + 0.4298 * x2
         + 0.1191 * x
         - 0.00232;
}

vec3 toneMapAgX(vec3 color)
{
    // Minimal AgX base-contrast approximation for linear Rec.709 input.
    // This target is UNORM, so keep the display-encoded result instead of
    // applying the reference implementation's linearizing EOTF.
    vec3 inset = vec3(
        dot(color, vec3(0.842479062253094, 0.0784335999999992, 0.0792237451477643)),
        dot(color, vec3(0.0423282422610123, 0.878468636469772, 0.0791661274605434)),
        dot(color, vec3(0.0423756549057051, 0.0784336, 0.879142973793104)));

    const float minEv = -12.47393;
    const float maxEv = 4.026069;
    vec3 encoded = clamp(
        log2(max(inset, vec3(1.0e-10, 1.0e-10, 1.0e-10))),
        vec3(minEv, minEv, minEv),
        vec3(maxEv, maxEv, maxEv));
    encoded = (encoded - minEv) / (maxEv - minEv);
    encoded = agxDefaultContrastApprox(encoded);

    vec3 displayEncoded = vec3(
        dot(encoded, vec3(1.19687900512017, -0.0980208811401368, -0.0990297440797205)),
        dot(encoded, vec3(-0.0528968517574562, 1.15190312990417, -0.0989611768448433)),
        dot(encoded, vec3(-0.0529716355144438, -0.0980434501171241, 1.15107367264116)));
    return saturate(displayEncoded);
}

struct VSOutput
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
};

[shader("vertex")]
VSOutput vertexMain(uint vertexIndex : SV_VertexID)
{
    VSOutput output;
    float2 positions[3] = {
        float2(-1.0, -1.0),
        float2( 3.0, -1.0),
        float2(-1.0,  3.0)
    };
    output.position = float4(positions[vertexIndex], 0.0, 1.0);
    output.uv = clipPositionToFramebufferUv(positions[vertexIndex]);
    return output;
}

[shader("fragment")]
float4 fragmentMain(VSOutput input) : SV_Target
{
#ifdef MGIP_TILE_DEFERRED
    float4 baseColorSample=tileBase.SubpassLoad();
    float4 packedSample=tileMaterial.SubpassLoad();
    float4 emissiveSample=tileEmissive.SubpassLoad();
    float depthSample=tileDepth.SubpassLoad().r;
#else
    float4 baseColorSample = getBindlessTexture(kGBufferBaseColorIndex).Sample(input.uv);
    float4 packedSample    = getBindlessTexture(kGBufferPackedNormalMaterialIndex).Sample(input.uv);
    float4 emissiveSample  = getBindlessTexture(kGBufferEmissiveIndex).Sample(input.uv);
    float  depthSample     = getBindlessTexture(kGBufferDepthIndex).Sample(input.uv).r;
#endif

    if(!productionLighting && lightCoarseCulling.debugInfo.x > 0.5)
    {
        return float4(computeCoarseCullHeatmap(input.uv, baseColorSample.rgb, depthSample > 0.0001), 1.0);
    }

    if(depthSample <= 0.0001)
    {
        // Linear HDR: the final color pass owns the single display transform. Applying ACES
        // here as well produced a double transform (ACES+gamma, then AgX+shoulder), which
        // lifted shadows ~1.4x and crushed highlights to ~0.35x versus any single-tonemap
        // reference.
        return float4(evaluateEnvironmentBackground(input.uv), 1.0);
    }

    vec3 worldPos = reconstructWorldPosition(input.uv, depthSample);
    vec3 N = decodeNormalOct(packedSample.rg);
    vec3 V = normalize(camera.cameraPosition - worldPos);
    vec3 baseColor = saturate(baseColorSample.rgb);
    float metallic = saturate(packedSample.b);
    float roughness = saturateRoughness(baseColorSample.a);
    float ao = saturate(packedSample.a);
    if(lighting.light.indirectLightingLifecycleInfo.x > 0.5)
    {
        ao *= saturate(getBindlessTexture(kAOTextureIndex).SampleLevel(input.uv, 0.0).r);
    }
    float viewDepth = computeViewDepth(worldPos);

    if(lightCoarseCulling.debugInfo.y > 0.5)
    {
        return float4(computeClusterHeatmap(input.uv, viewDepth, baseColor), 1.0);
    }

    // Host material views reuse the lighting debug selector without changing the shader ABI.
    const uint surfaceView = productionLighting ? 0u : uint(lighting.light.iblDebugInfo.x);
    if(surfaceView == 5u) return float4(baseColor, 1.0);
    if(surfaceView == 6u) return float4(N * 0.5 + 0.5, 1.0);
    if(surfaceView == 7u) return float4(float3(1.0 / (1.0 + abs(viewDepth) * 0.05)), 1.0);
    if(surfaceView == 8u) return float4(float3(roughness), 1.0);
    if(surfaceView == 9u) return float4(float3(metallic), 1.0);
    if(surfaceView == 10u) return float4(float3(ao), 1.0);
    if(surfaceView >= 11u && surfaceView <= 13u)
        return float4(hardwareProbeDebug(worldPos, N, V, surfaceView), 1.0);

    // Evaluate SSR first so its confidence can drive IBL specular blending, avoiding the
    // double-count that results from adding SSR on top of full IBL specular.
    float4 ssr = evaluateSSR(input.uv, N, V, baseColor, metallic, roughness);
    vec3 ambient = evaluateEnvironmentIBL(worldPos, N, V, baseColor, metallic, roughness, ao, ssr, input.uv);
    vec3 directColor = vec3(0.0, 0.0, 0.0);
    float shadowSignal = 1.0;
    if(lighting.light.indirectLightingLifecycleInfo.w > 0.5)
    {
        const float4 rtDiffSample = getBindlessTexture(kRTDirectDiffuseIndex).SampleLevel(input.uv, 0.0);
        const float3 rtSpecSample = getBindlessTexture(kRTDirectSpecularIndex).SampleLevel(input.uv, 0.0).rgb;
        const float3 F0 = lerp(float3(0.04, 0.04, 0.04), baseColor, metallic);
        const float3 kD = (1.0 - F0) * (1.0 - metallic);
        const vec3 rtDiffuse = all(isfinite(rtDiffSample.rgb))
            ? max(rtDiffSample.rgb, float3(0.0, 0.0, 0.0)) : float3(0.0, 0.0, 0.0);
        const vec3 rtSpecular = all(isfinite(rtSpecSample))
            ? max(rtSpecSample, float3(0.0, 0.0, 0.0)) : float3(0.0, 0.0, 0.0);
        directColor = kD * baseColor * rtDiffuse + rtSpecular;
        shadowSignal = isfinite(rtDiffSample.a) ? saturate(rtDiffSample.a) : 1.0;
    }
    else
    {
        DirectionalLightEvaluation directional =
            evaluateDirectionalLight(N, V, worldPos, baseColor, metallic, roughness);
        vec3 pointLights = evaluatePointLights(input.uv, N, V, worldPos, baseColor, metallic, roughness);
        directColor = directional.color + pointLights;
        shadowSignal = directional.shadowSignal;
    }
    vec3 emissiveAreaLights = evaluateFlaxEmissiveAreaLights(N, V, worldPos, baseColor, metallic, roughness);

    vec3 color = ambient + directColor + emissiveAreaLights + emissiveSample.rgb;
    // Term isolation views: 9 = direct + shadows only, 10 = indirect (GI) only. They let a dark
    // patch be attributed to the shadowed direct term or to the reconstructed indirect term
    // without guessing from the composited frame.
    if(rtgiEnabled() && lighting.light.indirectLightingLifecycleInfo.z > 8.5)
    {
        const int termView = int(lighting.light.indirectLightingLifecycleInfo.z + 0.5);
        if(termView == 9)
        {
            return vec4(directColor + emissiveSample.rgb, 1.0);
        }
        if(termView == 10)
        {
            return vec4(ambient + emissiveAreaLights, 1.0);
        }
    }
    return float4(color, shadowSignal); // linear HDR, see fragmentFinalColorMain
}

#ifdef MGIP_COMPACT_RASTER
float3 mobileIndirect(float3 world, float3 N, float3 V, float3 base, float metal, float rough, float ao)
{
    if(lighting.light.iblParams.x < 0.5 || lighting.light.iblParams.w < 0.5)
        return lighting.light.ambientColorAndTexelSize.rgb * base * ao;
    float3 R = reflect(-V,N);
    float mip = rough * lighting.light.iblParams.z;
    float3 spec = 0;
    float weight = 0;
#ifdef MGIP_TILE_DEFERRED
    float4 probe = lighting.light.reflectionProbeCenter;
    float4 box = lighting.light.reflectionProbeExtent;
    if(box.w > 0.5)
    {
        float3 relative = world - probe.xyz;
        float3 local = abs(relative) / box.xyz;
        weight = saturate(4.0*(1.0-max(local.x,max(local.y,local.z))));
        if(weight > 0)
        {
            float3 face = (box.xyz - sign(R)*relative) / max(abs(R),1e-5);
            float3 hit = relative + R * min(face.x,min(face.y,face.z));
            spec = getBindlessTexture(kSSRTextureIndex).SampleLevel(
                directionToEquirectUv(hit), rough*probe.w).rgb;
        }
    }
#endif
    // Fully covered pixels need only the local reflection, not a second lookup.
    float3 diffuse;
#ifdef GPU_DRIVEN_SPLIT_SUM_IBL
    if(lighting.light.iblDebugInfo.y > 0.5)
    {
        diffuse = iblIrradianceMap.SampleLevel(N,0).rgb / PI;
        if(weight < 1)
            spec = lerp(iblPrefilteredMap.SampleLevel(R,mip).rgb, spec, weight);
    }
    else
#endif
    {
        diffuse = sampleEquirectEnvironment(N, lighting.light.iblParams.z);
        if(weight < 1)
            spec = lerp(sampleEquirectEnvironment(R,mip), spec, weight);
    }
    float3 f0 = lerp(float3(0.04),base,metal);
    float2 brdf = approximateEnvironmentBRDF(saturate(dot(N,V)),rough);
    return max(0.0, (diffuse*base*(1.0-metal)*(1.0-f0) + spec*(f0*brdf.x+brdf.y)))
         * lighting.light.iblParams.y * ao;
}
#endif

#ifdef HMOBILE_APPLE_TILE
struct AppleTileInputs
{
    float4 base : SV_Target0;
    float4 material : SV_Target1;
    float4 emissive : SV_Target2;
    float4 depthBytes : SV_Target3;
};
struct AppleTileOutput { float4 hdr : SV_Target3; };
float4 shadeAppleTile(VSOutput input, AppleTileInputs tile)
#else
[shader("fragment")]
float4 fragmentHdrMain(VSOutput input) : SV_Target
#endif
{
#ifdef HMOBILE_APPLE_TILE
    float4 baseColorSample = tile.base;
    float4 packedSample = tile.material;
#ifdef HMOBILE_CINEMATIC
    if(packedSample.b>3.5) packedSample.ba=float2(0.,-.88);
    else if(packedSample.b>1.) packedSample.ba=float2(.1,1.);
#endif
    float4 emissiveSample = tile.emissive;
#ifdef HMOBILE_QUAD_DIFFUSE
    uint4 raw = IsHelperLane() ? uint4(0) : uint4(tile.depthBytes);
    uint4 b = raw & 255u;
#else
    uint4 b = uint4(tile.depthBytes);
#endif
    float depthSample = asfloat(b.x | (b.y << 8) | (b.z << 16) | (b.w << 24));
#ifdef HMOBILE_QUAD_DIFFUSE
    // All quad ops precede sky/debug exits. Every lane contributes initialized
    // values, including helper fragments on partial quads.
    float3 quadDiffuse = float3(0.0);
    if (productionLighting && flaxDDGIEnabled())
    {
        uint4 tags = raw >> 8;
        uint tag = tags.x | (tags.y << 3) | (tags.z << 6) | (tags.w << 9);
        bool surface = depthSample > 0.0001 && all(input.uv >= 0.0) && all(input.uv < 1.0);
        float3 p = surface ? reconstructWorldPosition(input.uv, depthSample) : float3(0.0);
        float3 n = surface ? decodeNormalOct(packedSample.rg) : float3(0, 1, 0);
        float3 eye = surface ? normalize(camera.cameraPosition - p) : float3(0, 0, 1);
        bool covered = surface && (lighting.light.ddgiFlaxRadianceSourceParams.y == 0u ||
                                   hardwareProbeWeight(p, n, eye) > 0.0);
        float3 dp = p - QuadReadLaneAt(p, 0);
        float3 n0 = QuadReadLaneAt(n, 0);
        uint tag0 = QuadReadLaneAt(tag, 0);
        float2 leader = QuadReadLaneAt(input.position.xy, 0);
        uint ok = uint(covered && tag != 0u && tag == tag0 && dot(n, n0) > 0.998 &&
                       abs(dot(dp, n0)) < 0.002 && dot(dp, dp) < 0.0025);
        uint agree = QuadReadLaneAt(ok, 0) & QuadReadLaneAt(ok, 1) &
                     QuadReadLaneAt(ok, 2) & QuadReadLaneAt(ok, 3);
        if (covered && (agree == 0u || all(input.position.xy == leader)))
            quadDiffuse = evaluateFlaxDDGIIrradiance(p, n, eye);
        float3 sharedValue = QuadReadLaneAt(quadDiffuse, 0);
        if (agree != 0u) quadDiffuse = sharedValue;
    }
#endif
#elif defined(MGIP_TILE_DEFERRED)
    float4 baseColorSample=tileBase.SubpassLoad();
    float4 packedSample=tileMaterial.SubpassLoad();
    float4 emissiveSample=tileEmissive.SubpassLoad();
    float depthSample=tileDepth.SubpassLoad().r;
#else
    float4 baseColorSample = getBindlessTexture(kGBufferBaseColorIndex).Sample(input.uv);
    float4 packedSample    = getBindlessTexture(kGBufferPackedNormalMaterialIndex).Sample(input.uv);
    float4 emissiveSample  = getBindlessTexture(kGBufferEmissiveIndex).Sample(input.uv);
    float  depthSample     = getBindlessTexture(kGBufferDepthIndex).Sample(input.uv).r;
#endif

#ifdef MGIP_COMPACT_RASTER
    if (depthSample <= 0.0001)
        return float4(evaluateEnvironmentBackground(input.uv), 1.0);
    float3 worldPos = reconstructWorldPosition(input.uv, depthSample);
    float3 N = decodeNormalOct(packedSample.rg);
    float3 V = normalize(camera.cameraPosition - worldPos);
    float3 baseColor = saturate(baseColorSample.rgb);
    float metallic = saturate(packedSample.b);
    float roughness = saturateRoughness(baseColorSample.a);
    DirectionalLightEvaluation sun = evaluateDirectionalLight(N, V, worldPos, baseColor, metallic, roughness);
    float3 direct = sun.color + evaluatePointLights(input.uv, N, V, worldPos, baseColor, metallic, roughness);
    float3 ambient = mobileIndirect(worldPos,N,V,baseColor,metallic,roughness,saturate(packedSample.a));
    float3 hdrColor = max(ambient + direct + emissiveSample.rgb, 0.0);
    float shadowSignal = sun.shadowSignal;
#else
    if(!productionLighting && lightCoarseCulling.debugInfo.x > 0.5)
    {
        return float4(computeCoarseCullHeatmap(input.uv, baseColorSample.rgb, depthSample > 0.0001), 1.0);
    }

    // T6.3: RTGI debug view bypasses lighting and displays the selected target.
    const int rtgiDebugView = int(max(lighting.light.indirectLightingLifecycleInfo.z, 0.0) + 0.5);
    // Views 9/10 are term-isolation passes: they are produced by the lighting path below, not by
    // evaluateRTGIDebugView, so they must fall through instead of bypassing it.
    if(rtgiDebugView > 0 && rtgiDebugView < 9 && rtgiEnabled())
    {
        return float4(evaluateRTGIDebugView(rtgiDebugView, input.uv), 1.0);
    }

    if(depthSample <= 0.0001)
    {
        float3 background = evaluateEnvironmentBackground(input.uv);
#ifdef HMOBILE_CINEMATIC
        // The distant forest in the environment is beyond the last crowns.
        // Continue the same atmospheric path through gaps in the foliage.
        if(productionLighting && camera.shadowDirectionAndSlopeBias.y==1.)
        {
            float blend = smoothstep(26.,44.,-camera.cameraPosition.z);
            if(blend>0.)
            {
                float3 horizon = camera.cameraPosition + 110.*reconstructWorldRay(input.uv);
                background = lerp(background,bistroAerial(background,horizon),blend);
            }
        }
#endif
        return float4(background, 1.0);
    }

    vec3 worldPos = reconstructWorldPosition(input.uv, depthSample);
    vec3 N = decodeNormalOct(packedSample.rg);
    vec3 V = normalize(camera.cameraPosition - worldPos);
    vec3 baseColor = saturate(baseColorSample.rgb);
    float metallic = saturate(packedSample.b);
    float roughness = saturateRoughness(baseColorSample.a);
#ifdef HMOBILE_CINEMATIC
    float ao = saturate(abs(packedSample.a));
#else
    float ao = saturate(packedSample.a);
#endif
#ifndef HMOBILE_APPLE_TILE
    if(lighting.light.indirectLightingLifecycleInfo.x > 0.5)
    {
        ao *= saturate(getBindlessTexture(kAOTextureIndex).SampleLevel(input.uv, 0.0).r);
    }
#endif
    float viewDepth = computeViewDepth(worldPos);

    // Host material views reuse the lighting debug selector without changing the shader ABI.
    const uint surfaceView = productionLighting ? 0u : uint(lighting.light.iblDebugInfo.x);
    if(surfaceView == 5u) return float4(baseColor, 1.0);
    if(surfaceView == 6u) return float4(N * 0.5 + 0.5, 1.0);
    if(surfaceView == 7u) return float4(float3(1.0 / (1.0 + abs(viewDepth) * 0.05)), 1.0);
    if(surfaceView == 8u) return float4(float3(roughness), 1.0);
    if(surfaceView == 9u) return float4(float3(metallic), 1.0);
    if(surfaceView == 10u) return float4(float3(ao), 1.0);
    if(surfaceView >= 11u && surfaceView <= 13u)
        return float4(hardwareProbeDebug(worldPos, N, V, surfaceView), 1.0);

#ifdef HMOBILE_APPLE_TILE
    if(surfaceView == 14u)
        return float4(evaluatePointLights(input.uv, N, V, worldPos, baseColor, metallic, roughness), 1.0);
    if(surfaceView == 15u)
        return float4(evaluateDirectionalLight(N, V, worldPos, baseColor, metallic, roughness).color, 1.0);
    if(surfaceView == 16u)
        return float4(evaluatePointLightsCoarse(input.uv, N, V, worldPos, baseColor, metallic, roughness), 1.0);
#endif
    // Evaluate SSR first so its confidence can drive IBL specular blending.
#ifdef HMOBILE_APPLE_TILE
    const float4 ssr = float4(0.0);
#else
    float4 ssr = evaluateSSR(input.uv, N, V, baseColor, metallic, roughness);
#endif
    vec3 ambient = evaluateEnvironmentIBL(worldPos, N, V, baseColor, metallic, roughness, ao, ssr, input.uv
#ifdef HMOBILE_QUAD_DIFFUSE
        , quadDiffuse
#endif
        );
    vec3 directColor = vec3(0.0, 0.0, 0.0);
    float shadowSignal = 1.0;
#ifndef HMOBILE_APPLE_TILE
    if(lighting.light.indirectLightingLifecycleInfo.w > 0.5)
    {
        const float4 rtDiffSample = getBindlessTexture(kRTDirectDiffuseIndex).SampleLevel(input.uv, 0.0);
        const float3 rtSpecSample = getBindlessTexture(kRTDirectSpecularIndex).SampleLevel(input.uv, 0.0).rgb;
        const float3 F0 = lerp(float3(0.04, 0.04, 0.04), baseColor, metallic);
        const float3 kD = (1.0 - F0) * (1.0 - metallic);
        const vec3 rtDiffuse = all(isfinite(rtDiffSample.rgb))
            ? max(rtDiffSample.rgb, float3(0.0, 0.0, 0.0)) : float3(0.0, 0.0, 0.0);
        const vec3 rtSpecular = all(isfinite(rtSpecSample))
            ? max(rtSpecSample, float3(0.0, 0.0, 0.0)) : float3(0.0, 0.0, 0.0);
        directColor = kD * baseColor * rtDiffuse + rtSpecular;
        shadowSignal = isfinite(rtDiffSample.a) ? saturate(rtDiffSample.a) : 1.0;
    }
    else
#endif
    {
        DirectionalLightEvaluation directional =
            evaluateDirectionalLight(N, V, worldPos, baseColor, metallic, roughness);
        vec3 pointLights = evaluatePointLights(input.uv, N, V, worldPos, baseColor, metallic, roughness);
#ifdef HMOBILE_APPLE_TILE
        if(surfaceView == 17u) pointLights = vec3(0.0);
#endif
        shadowSignal = directional.shadowSignal;
#ifdef HMOBILE_CINEMATIC
        // Apply blade coverage to the sun only. Preserve local lights,
        // bounced radiance and the ground's physical base colour.
        float grassSun = 1. - saturate(packedSample.a - 2.);
        directional.color *= grassSun;
        shadowSignal *= grassSun;
#endif
        directColor = directional.color + pointLights;
    }
#ifdef HMOBILE_APPLE_TILE
    // Hardware probes resolve emission at the ray hit. No proxy area lights are uploaded.
    vec3 emissiveAreaLights = vec3(0.0);
#else
    vec3 emissiveAreaLights = evaluateFlaxEmissiveAreaLights(N, V, worldPos, baseColor, metallic, roughness);
#endif

    vec3 hdrColor =
        max(ambient + directColor + emissiveAreaLights + emissiveSample.rgb, 0.0);
#ifdef HMOBILE_CINEMATIC
    if (productionLighting)
    {
        float3 sunDir=normalize(lighting.light.lightDirectionAndShadowStrength.xyz);
        // Thin green surfaces use a wrapped backlight lobe, not opaque Lambert shading.
        float leaf=packedSample.a<0 ? 1. : 0.;
        float back=saturate(dot(-N,sunDir));
        // The broad transmitted sky term remains in shade. The forward
        // scattering lobe follows actual sun visibility through the canopy.
        hdrColor+=leaf*baseColor*back*(.12+.34*shadowSignal*pow(saturate(dot(-V,sunDir)),5.));
        // Broad sky fill preserves colour where probe visibility is very low.
        hdrColor+=baseColor*(1.-metallic)*ao*float3(.031,.041,.055)*(.42+.58*saturate(N.y));
        // Warm diffuse return from sunlit paving on vertical facades.
        float groundBounce=(1.-saturate(N.y))*(1.-smoothstep(1.,6.,worldPos.y));
        hdrColor+=baseColor*ao*(1.-metallic)*float3(.042,.032,.023)*groundBounce;
        float coat=metallic*smoothstep(.56,.9,1.-roughness);
        if(coat>.01)
            hdrColor+=coat*evaluateDirectBRDF(N,V,sunDir,lighting.light.lightColorAndNormalBias.rgb,
                         float3(.04),1.,.16)*shadowSignal*.26;
        hdrColor=bistroAerial(hdrColor,worldPos);
    }
#endif
    // Term isolation views: 9 = direct + shadows, 10 = indirect (GI). Lets a dark patch be
    // attributed to the shadowed direct term or to the reconstructed indirect term.
    if(rtgiEnabled())
    {
        const int termView = int(lighting.light.indirectLightingLifecycleInfo.z + 0.5);
        if(termView == 9 || termView == 12)
        {
            hdrColor = directColor + emissiveSample.rgb;
        }
        else if(termView == 10 || termView == 13)
        {
            hdrColor = ambient + emissiveAreaLights;
        }
        // T003 numeric readbacks via MGIP_RTGI_DEBUG (not PTDebugQuad mode numbers):
        // 11 = full Lo, 12 = direct + emission, 13 = indirect, all before HDR stability quantization.
        // Keep legacy 9/10 and the default viewport unchanged. Separately quantizing those terms
        // destroys additivity, so their dumps cannot verify a FP16-only composition error bound.
        if(termView >= 11 && termView <= 13)
        {
            return float4(max(hdrColor, 0.0), shadowSignal);
        }
    }

#endif
#ifdef HMOBILE_CINEMATIC
    // Preserve smooth penumbrae and fog through the FP16 temporal input.
    return float4(max(hdrColor, 0.0), shadowSignal);
#else
    // Quantize in log2 space so each step is *relative* (2^(1/32) ~ 2.2%).
    // A linear floor() snapped every channel independently, which turned a dim
    // GI contribution such as (0.04, 0.02, 0.018) into the saturated
    // single-channel value (1/32, 0, 0) -- the red/green/olive speckles -- and
    // zeroed any pixel whose luminance sat below one linear 1/32 step (0.0156),
    // which reads as hard-edged black blotches in the vaulted interior.
    // Relative steps keep the hue, keep the energy of dim GI, and still
    // quantize the signal for temporal stability.
    const float hdrStabilityLevels = 32.0;
    const vec3 quantizableHdrColor = max(hdrColor, vec3(5.9604645e-8)); // 2^-24
    const vec3 stableHdrColor = exp2(
        floor(log2(quantizableHdrColor) * hdrStabilityLevels + 0.375) /
        hdrStabilityLevels);

    return float4(stableHdrColor, shadowSignal);
#endif
}

#ifdef HMOBILE_APPLE_TILE
[shader("fragment")]
AppleTileOutput fragmentHdrMain(VSOutput input, AppleTileInputs tile)
{
    AppleTileOutput result;
    result.hdr = shadeAppleTile(input, tile);
    return result;
}
#endif

[shader("fragment")]
float4 fragmentSkyboxMain(VSOutput input) : SV_Target
{
    return float4(evaluateEnvironmentBackground(input.uv), 1.0);
}

int selectTemporalSceneColorIndex()
{
    return postProcess.params5.x > 0.5 ? kSceneColorHistoryWriteIndex : kSceneColorHdrIndex;
}

float3 samplePostTexture(int textureIndex, float2 uv)
{
    return max(getBindlessTexture(textureIndex).Sample(uv).rgb, 0.0);
}

float luminance(float3 color)
{
    return dot(color, float3(0.2126, 0.7152, 0.0722));
}

float3 karisAverage(float3 a, float3 b, float3 c, float3 d)
{
    float wa = 1.0 / (1.0 + luminance(a));
    float wb = 1.0 / (1.0 + luminance(b));
    float wc = 1.0 / (1.0 + luminance(c));
    float wd = 1.0 / (1.0 + luminance(d));
    return (a * wa + b * wb + c * wc + d * wd) / max(wa + wb + wc + wd, 1.0e-4);
}

float3 sampleBloomKaris2x2(int textureIndex, float2 uv, float2 texelSize)
{
    float2 o = texelSize * 0.5;
    float3 a = samplePostTexture(textureIndex, uv + float2(-o.x, -o.y));
    float3 b = samplePostTexture(textureIndex, uv + float2( o.x, -o.y));
    float3 c = samplePostTexture(textureIndex, uv + float2(-o.x,  o.y));
    float3 d = samplePostTexture(textureIndex, uv + float2( o.x,  o.y));
    return karisAverage(a, b, c, d);
}

float4 sampleBloomRGBA(int textureIndex, float2 uv)
{
    return max(getBindlessTexture(textureIndex).Sample(uv), 0.0);
}

float4 sampleBloomDownsample13Tap(int textureIndex, float2 uv, float2 texelSize)
{
    float x = texelSize.x;
    float y = texelSize.y;

    float4 a = sampleBloomRGBA(textureIndex, uv + float2(-2.0 * x,  2.0 * y));
    float4 b = sampleBloomRGBA(textureIndex, uv + float2( 0.0,      2.0 * y));
    float4 c = sampleBloomRGBA(textureIndex, uv + float2( 2.0 * x,  2.0 * y));
    float4 d = sampleBloomRGBA(textureIndex, uv + float2(-2.0 * x,  0.0));
    float4 e = sampleBloomRGBA(textureIndex, uv);
    float4 f = sampleBloomRGBA(textureIndex, uv + float2( 2.0 * x,  0.0));
    float4 g = sampleBloomRGBA(textureIndex, uv + float2(-2.0 * x, -2.0 * y));
    float4 h = sampleBloomRGBA(textureIndex, uv + float2( 0.0,     -2.0 * y));
    float4 i = sampleBloomRGBA(textureIndex, uv + float2( 2.0 * x, -2.0 * y));
    float4 j = sampleBloomRGBA(textureIndex, uv + float2(-x,  y));
    float4 k = sampleBloomRGBA(textureIndex, uv + float2( x,  y));
    float4 l = sampleBloomRGBA(textureIndex, uv + float2(-x, -y));
    float4 m = sampleBloomRGBA(textureIndex, uv + float2( x, -y));

    return e * 0.125
         + (a + c + g + i) * 0.03125
         + (b + d + f + h) * 0.0625
         + (j + k + l + m) * 0.125;
}

float4 sampleBloomUpsampleTent(int textureIndex, float2 uv, float2 texelSize, float radius)
{
    float2 d = texelSize * radius;
    float4 color = sampleBloomRGBA(textureIndex, uv + float2(-d.x, -d.y)) * 1.0;
    color += sampleBloomRGBA(textureIndex, uv + float2( 0.0, -d.y)) * 2.0;
    color += sampleBloomRGBA(textureIndex, uv + float2( d.x, -d.y)) * 1.0;
    color += sampleBloomRGBA(textureIndex, uv + float2(-d.x,  0.0)) * 2.0;
    color += sampleBloomRGBA(textureIndex, uv) * 4.0;
    color += sampleBloomRGBA(textureIndex, uv + float2( d.x,  0.0)) * 2.0;
    color += sampleBloomRGBA(textureIndex, uv + float2(-d.x,  d.y)) * 1.0;
    color += sampleBloomRGBA(textureIndex, uv + float2( 0.0,  d.y)) * 2.0;
    color += sampleBloomRGBA(textureIndex, uv + float2( d.x,  d.y)) * 1.0;
    return color * 0.0625;
}

float computeAdaptiveExposure()
{
    float total = 0.0;
    [unroll]
    for(int y = 0; y < 4; ++y)
    {
        [unroll]
        for(int x = 0; x < 4; ++x)
        {
            float2 uv = float2((float(x) + 0.5) * 0.25, (float(y) + 0.5) * 0.25);
#ifdef MGIP_TILE_POST
            if (postProcess.params0.w > 0.5)
                total += getBindlessTexture(kBloomOutputIndex).SampleLevel(uv, 0).a;
            else
#endif
                total += luminance(getBindlessTexture(selectTemporalSceneColorIndex()).Sample(uv).rgb);
        }
    }
    float averageLum = max(total * (1.0 / 16.0), 1.0e-4);
    return clamp(postProcess.params2.y / averageLum, postProcess.params2.z, postProcess.params2.w);
}

float3 sampleColorGradingLut(float3 color)
{
    const float lutSize = 32.0;
    const float lutWidth = lutSize * lutSize;
    float3 coord = saturate(color) * (lutSize - 1.0);
    float slice0 = floor(coord.b);
    float slice1 = min(slice0 + 1.0, lutSize - 1.0);
    float blend = frac(coord.b);

    float2 uv0 = (float2(coord.r + slice0 * lutSize, coord.g) + 0.5) / float2(lutWidth, lutSize);
    float2 uv1 = (float2(coord.r + slice1 * lutSize, coord.g) + 0.5) / float2(lutWidth, lutSize);
    float3 grade0 = max(getBindlessTexture(kColorGradingLutIndex).SampleLevel(uv0, 0.0).rgb, 0.0);
    float3 grade1 = max(getBindlessTexture(kColorGradingLutIndex).SampleLevel(uv1, 0.0).rgb, 0.0);
    return lerp(grade0, grade1, blend);
}

// Single-pass HDR Log2-shaper 3D LUT matching Blender OCIO AllocationTransform lg2 [-10.0, 4.5].
// Replaces toneMapACES + LDR color LUT in one table lookup.
float3 toneMapHdrLut(float3 hdrColor)
{
    const float minEv = -10.0;
    const float maxEv = 4.5;
    const float minLin = 9.765625e-4; // 2^-10
    float3 logCoord = saturate((log2(max(hdrColor, float3(minLin))) - minEv) / (maxEv - minEv));
    return sampleColorGradingLut(logCoord);
}

float3 applyColorGrade(float3 color, float2 uv)
{
    float gray = luminance(color);
    color = lerp(float3(gray, gray, gray), color, postProcess.params3.x);
    color = (color - 0.5) * postProcess.params3.y + 0.5;
    color = pow(max(color, 0.0), float3(1.0 / max(postProcess.params3.z, 0.01)));
    const int tonemapMode = int(postProcess.params4.w + 0.5);
    if (tonemapMode != 2 && postProcess.params4.z > 0.0)
        color = lerp(color, sampleColorGradingLut(color), saturate(postProcess.params4.z));

    float2 centeredUv = uv * 2.0 - 1.0;
    float vignette = saturate(1.0 - dot(centeredUv, centeredUv) * postProcess.params3.w);
    return color * vignette;
}

float proceduralLensDirt(float2 uv)
{
    float grain = frac(sin(dot(floor(uv * 32.0), float2(12.9898, 78.233))) * 43758.5453);
    float smudge = 0.5 + 0.5 * sin((uv.x + uv.y) * 32.0) * sin((uv.x - uv.y) * 17.0);
    float radial = saturate(1.0 - length(uv - 0.5) * 1.45);
    return saturate((grain * 0.35 + smudge * 0.65) * radial);
}

[shader("fragment")]
float4 fragmentBloomPrefilterMain(VSOutput input) : SV_Target
{
    float3 hdrColor = sampleBloomKaris2x2(selectTemporalSceneColorIndex(), input.uv, postProcess.params1.xy);
    float meter = 1.0;
#ifdef MGIP_TILE_POST
    // Preserve pre-threshold luminance in the unused RGBA16F bloom alpha.
    // Limit the influence of isolated HDR emitters on the exposure only.
    meter = min(luminance(hdrColor), 2.0);
#endif
    float threshold = max(postProcess.params0.z, 0.0);
    if(threshold > 0.001)
    {
        float brightness = max(hdrColor.r, max(hdrColor.g, hdrColor.b));
        float contribution = smoothstep(threshold * 0.5, threshold, brightness);
        hdrColor *= contribution;
    }
    return float4(hdrColor, meter);
}

[shader("fragment")]
float4 fragmentBloomDownsampleMain(VSOutput input) : SV_Target
{
    int sourceIndex = postProcess.params5.y > 0.5 ? int(postProcess.params5.y + 0.5) : kBloomHalfIndex;
    float4 reduced = sampleBloomDownsample13Tap(sourceIndex, input.uv, postProcess.params1.xy);
#ifdef MGIP_TILE_POST
    // At eighth resolution, each of the 4x4 regions represents an 8x8
    // grid of filtered quarter-res footprints. Final color samples the
    // region centers, well away from boundaries after the tent upsample.
    if (sourceIndex == kBloomQuarterIndex && postProcess.params2.x > 0.5)
    {
        float2 origin = floor(input.uv * 4.0) * 0.25;
        float sum = 0;
        [loop] for (int y = 0; y < 8; ++y)
            [unroll] for (int x = 0; x < 8; ++x)
                sum += getBindlessTexture(kBloomQuarterIndex).SampleLevel(
                    origin + (float2(x,y) + 0.5) / 32.0, 0).a;
        reduced.a = sum / 64.0;
    }
#endif
    return reduced;
}

[shader("fragment")]
float4 fragmentBloomUpsampleMain(VSOutput input) : SV_Target
{
    int currentIndex = int(postProcess.params5.y + 0.5);
    int lowerIndex = int(postProcess.params5.z + 0.5);
    float radius = max(postProcess.params5.w, 0.25);
    float3 current = samplePostTexture(currentIndex, input.uv);
    float4 lower = sampleBloomUpsampleTent(lowerIndex, input.uv, postProcess.params1.xy, radius);
    return float4(current + lower.rgb, lower.a);
}

#ifdef HMOBILE_CINEMATIC
#include "hmobile_quality_screen.h"
#endif

[shader("fragment")]
float4 fragmentFinalColorMain(VSOutput input) : SV_Target
{
    if(postProcess.params5.w > 0.5)
    {
        float2 velocity = getBindlessTexture(kVelocityIndex).Sample(input.uv).rg;
        float magnitude = saturate(length(velocity) * 64.0);
        return float4(magnitude, magnitude, magnitude, 1.0);
    }

    float3 hdrColor = getBindlessTexture(selectTemporalSceneColorIndex()).Sample(input.uv).rgb;
#ifdef HMOBILE_CINEMATIC
    hdrColor = qualityComposite(input.uv,hdrColor);
#endif
#ifdef MGIP_TILE_POST
    if(lighting.light.indirectLightingLifecycleInfo.x > 0.5)
        hdrColor *= lerp(1.0, saturate(getBindlessTexture(kAOTextureIndex).SampleLevel(input.uv,0).r), 0.55);
#endif
    // Disabled effects have no input textures to resolve on the mobile path.
    if (postProcess.params0.w > 0.0 && postProcess.params0.y != 0.0)
    {
        float3 bloom = samplePostTexture(kBloomOutputIndex, input.uv);
#ifndef MGIP_TILE_POST
        if(luminance(bloom) <= 1.0e-6)
        {
            bloom = samplePostTexture(kBloomHalfIndex, input.uv) * 0.65
                  + samplePostTexture(kBloomQuarterIndex, input.uv) * 0.35;
        }
#endif
        if (postProcess.params4.x > 0.0)
            bloom += bloom * (proceduralLensDirt(input.uv) * postProcess.params4.y * postProcess.params4.x);
        hdrColor += bloom * postProcess.params0.y * postProcess.params0.w;
    }
    float exposure = postProcess.params2.x > 0.5 ? computeAdaptiveExposure() : postProcess.params0.x;
    float3 color = hdrColor * exposure;
    // Single display transform for the whole frame (0=ACES, 1=AgX, 2=Single-pass HDR Log2-shaper 3D LUT).
    const int tonemapMode = int(postProcess.params4.w + 0.5);
    if (tonemapMode == 2)
        color = toneMapHdrLut(max(color, 0.0));
    else if (tonemapMode == 1)
        color = toneMapAgX(max(color, 0.0));
    else
        color = toneMapACES(max(color, 0.0));
    // The former "Blender-reference display shoulder" and shadow compression were removed: they were
    // tuned downstream of AgX to compensate for the double transform, and with one transform they
    // have nothing left to compensate.
    color = applyColorGrade(color, input.uv);
#ifdef HMOBILE_CINEMATIC
    // Fixed, achromatic sub-code dither on the final display grid only.
    float noise = frac(52.9829189 * frac(dot(floor(input.position.xy), float2(.06711056, .00583715))));
    return float4(floor(saturate(color) * 255.0 + noise) / 255.0, 1.0);
#else
    // Move the UNORM midpoint by 0.001 code values, beyond the measured driver
    // rounding delta but far below a visible 8-bit quantization step.
    const vec3 stableDisplayColor =
        floor(saturate(color) * 255.0 + 0.499) * (1.0 / 255.0);
    return float4(stableDisplayColor, 1.0);
#endif
}

[shader("fragment")]
float4 fragmentVelocityMain(VSOutput input) : SV_Target
{
#ifdef HMOBILE_CINEMATIC
    float2 actor=combinedTextureLoad(getBindlessTexture(kGBufferPackedNormalMaterialIndex),int3(int2(input.position.xy),0)).ba;
    if(actor.x>3.5) return float4((actor.x-5.)/16.,actor.y,0.,1.);
    if(actor.x>1.) return float4((actor.x-2.)/16.,actor.y,0.,1.);
#endif
#ifdef HMOBILE_APPLE_TILE
    float depthSample = combinedTextureLoad(getBindlessTexture(kGBufferDepthIndex), int3(int2(input.position.xy), 0)).r;
#else
    float depthSample = getBindlessTexture(kGBufferDepthIndex).Sample(input.uv).r;
#endif
    if(depthSample <= 0.0001)
    {
        return float4(0.0, 0.0, 0.0, 1.0);
    }

    float2 currentNdc = framebufferUvToNdc(input.uv);
    float4 currentClip = float4(currentNdc, depthSample, 1.0);
    float4 worldPos = mul(camera.inverseViewProjection, currentClip);
    worldPos.xyz /= max(worldPos.w, 1.0e-5);
    worldPos.w = 1.0;

    float4 currentUnjitteredClip = mul(camera.unjitteredViewProjection, worldPos);
    float2 currentUnjitteredUv = ndcToFramebufferUv(
        currentUnjitteredClip.xy / max(currentUnjitteredClip.w, 1.0e-5));
    float4 previousClip = mul(camera.prevUnjitteredViewProjection, worldPos);
    float2 previousUv = ndcToFramebufferUv(
        previousClip.xy / max(previousClip.w, 1.0e-5));
    float2 velocity = currentUnjitteredUv - previousUv;
    return float4(velocity, 0.0, 1.0);
}

float3 rgbToYCoCg(float3 c)
{
    return float3(
        dot(c, float3(0.25, 0.5, 0.25)),
        dot(c, float3(0.5, 0.0, -0.5)),
        dot(c, float3(-0.25, 0.5, -0.25)));
}

float3 yCoCgToRgb(float3 c)
{
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// 辅助：float3 三分量最大值
float taaMax3(float3 v) { return max(v.x, max(v.y, v.z)); }

// Filament tonemap：c/(1+max3(c))，压制 HDR 高光
float3 taaTonemapRgb(float3 c) { return c / (1.0 + taaMax3(c)); }

// Filament untonemap：逆变换，epsilon 防除零（epsilon = 1/65504）
float3 taaUntonemapRgb(float3 c)
{
    const float eps = 1.0 / 65504.0;
    return c / max(eps, 1.0 - taaMax3(c));
}

// Catmull-Rom 5-tap 历史采样（去掉 4 个角采样），移植自 Filament taa.mat:197-259
// texSize = 1.0 / texelSize（即像素分辨率），texelSize = params1.zw
float3 sampleCatmullRom5Tap(int texIdx, float2 uv, float2 texSize)
{
    float2 samplePos = uv * texSize;
    float2 texPos1   = floor(samplePos - 0.5) + 0.5;
    float2 f         = samplePos - texPos1;
    float2 f2        = f * f;
    float2 f3        = f2 * f;
    float2 w0  = f2 - 0.5 * (f3 + f);
    float2 w1  = 1.5 * f3 - 2.5 * f2 + 1.0;
    float2 w3  = 0.5 * (f3 - f2);
    float2 w2  = 1.0 - w0 - w1 - w3;
    float2 w12 = w1 + w2;
    float2 invTex   = 1.0 / texSize;
    float2 texPos0  = (texPos1 - 1.0) * invTex;
    float2 texPos3  = (texPos1 + 2.0) * invTex;
    float2 texPos12 = (texPos1 + w2 / w12) * invTex;
    float k0 = w12.x * w0.y;
    float k1 = w0.x  * w12.y;
    float k2 = w12.x * w12.y;
    float k3 = w3.x  * w12.y;
    float k4 = w12.x * w3.y;
    float3 s0 = getBindlessTexture(texIdx).SampleLevel(float2(texPos12.x, texPos0.y),  0).rgb;
    float3 s1 = getBindlessTexture(texIdx).SampleLevel(float2(texPos0.x,  texPos12.y), 0).rgb;
    float3 s2 = getBindlessTexture(texIdx).SampleLevel(float2(texPos12.x, texPos12.y), 0).rgb;
    float3 s3 = getBindlessTexture(texIdx).SampleLevel(float2(texPos3.x,  texPos12.y), 0).rgb;
    float3 s4 = getBindlessTexture(texIdx).SampleLevel(float2(texPos12.x, texPos3.y),  0).rgb;
    float3 result = k0*s0 + k1*s1 + k2*s2 + k3*s3 + k4*s4;
    float kSum = k0 + k1 + k2 + k3 + k4;
    return max(float3(0), result / kSum);
}

// Lanczos 重建核（Filament PostProcessManager filterWeights 同款，a = filterWidth）
float taaLanczos(float x, float a)
{
    if(x <= 1.0e-5)
    {
        return 1.0;
    }
    if(abs(x) <= a)
    {
        const float pix = 3.14159265 * x;
        return (a * sin(pix) * sin(pix / a)) / (pix * pix);
    }
    return 0.0;
}

// 盒裁剪：YCoCg 逐通道 clamp（Karis 2014 neighborhood clamp）。
// 线裁剪（沿 history→filtered）与向心收缩（clip_aabb）都存在同一缺陷：
// 色度通道出界时收缩参数作用于所有通道，亮度被一并拖向当前帧亮值——
// 1px 竖线状单帧镜面尖峰所在列的盒中心/盒面是亮的，历史亮度因此被
// 色度违例劫持抬高，尖峰穿透抑制（实测泄漏 40~60/255）。
// 逐通道 clamp 让亮度只受亮度盒约束（尖峰列的横向邻居是暗的，
// crossMin 使 boxMin.Y 保持暗），色度违例只修正色度，代价是强色彩
// 边缘可能有轻微色相偏移——相对逐帧闪烁可接受。
float3 taaClipToBox(float3 boxMin, float3 boxMax, float3 filtered, float3 history)
{
    return clamp(history, boxMin, boxMax);
}

[shader("fragment")]
float4 fragmentTAAResolveMain(VSOutput input) : SV_Target
{
    const float4 currentSceneColor =
        getBindlessTexture(kSceneColorHdrIndex).SampleLevel(input.uv, 0.0);
    float3 currentColor = currentSceneColor.rgb;
    // The producer writes [0,1]. Treat malformed/uninitialized alpha as neutral
    // so the reactive path fails safe instead of rejecting history everywhere.
    const float currentShadowSignal =
        currentSceneColor.a >= 0.0 && currentSceneColor.a <= 1.0
            ? currentSceneColor.a
            : 1.0;
    // TAA 关闭早退（行为不变）
    if(postProcess.params5.x <= 0.5 || postProcess.params5.y <= 0.5)
    {
        return float4(max(currentColor, 0.0), currentShadowSignal);
    }

    // 调试开关（params4 = filterInput / varianceBox / lottes / catmullRom）与当前帧 jitter（params2.xy，像素单位）
    const bool useFilterInput = postProcess.params4.x > 0.5;
    const bool useVarianceBox = postProcess.params4.y > 0.5;
    const bool useLottes      = postProcess.params4.z > 0.5;
    const bool useCatmullRom  = postProcess.params4.w > 0.5;
    const float2 jitterPx     = postProcess.params2.xy;
    const float2 inputTexel   = postProcess.params1.xy;
    const float2 historyTexel = postProcess.params1.zw;
    const float2 jitterUv     = jitterPx * inputTexel;

    // --- 1. velocity 重投影 ---
    // filterInput=true 时 resolve 重建未抖动像素中心，velocity 需在当前抖动覆盖位置采样；
    // filterInput=false 时当前样本代表 input.uv + jitterUv，对应 velocity 直接采 input.uv。
    const float2 targetCurrentUv  = useFilterInput ? input.uv : input.uv + jitterUv;
#ifdef MGIP_TILE_POST
    // Reproject directly from stored depth without a full-resolution velocity attachment.
    float2 sampleUv = targetCurrentUv - jitterUv;
    float depth = getBindlessTexture(kGBufferDepthIndex).SampleLevel(sampleUv,0).r;
    float4 world = mul(camera.inverseViewProjection,float4(framebufferUvToNdc(sampleUv),depth,1));
    float4 prev = mul(camera.prevUnjitteredViewProjection,world);
    if(prev.w <= 1e-5) return currentSceneColor;
    float2 velocity = targetCurrentUv - ndcToFramebufferUv(prev.xy/prev.w);
#else
    float2 velocity  = getBindlessTexture(kVelocityIndex).SampleLevel(targetCurrentUv - jitterUv, 0.0).xy;
#endif
    float2 historyUv = targetCurrentUv - velocity;

    // --- 2. 历史采样（Catmull-Rom 5-tap 或双线性）---
    float2 historyTexSize = 1.0 / historyTexel;
    float3 historyRgb = useCatmullRom
        ? sampleCatmullRom5Tap(kSceneColorHistoryReadIndex, historyUv, historyTexSize)
        : getBindlessTexture(kSceneColorHistoryReadIndex).SampleLevel(historyUv, 0).rgb;
    const float historyAlpha =
        getBindlessTexture(kSceneColorHistoryReadIndex).SampleLevel(historyUv, 0.0).a;
    const float historyShadowSignal =
        historyAlpha >= 0.0 && historyAlpha <= 1.0 ? historyAlpha : 1.0;
    const float shadowSignalDelta = abs(currentShadowSignal - historyShadowSignal);
    // A single 3x3 PCF tap changes visibility by 1/9. Reject well before that
    // while retaining temporal accumulation for sub-percent quantization noise.
    const float shadowReactiveFactor = smoothstep(0.01, 0.05, shadowSignalDelta);

    // --- 2.5 运动感知门控：velocity 转像素单位，用于降低运动像素的历史权重并禁用静态假设启发式 ---
    // 相机/物体运动使像素覆盖不同表面，此时 (a) 防火花上限不应以旧表面亮度为基准，
    // (b) Lottes 不应在亮度差时锁死历史，(c) 应降低 blendWeight 加速收敛到当前帧。
    const float2 velocityPixels = velocity * historyTexSize;
    const float  motionPixels   = length(velocityPixels);
    const float  motionFactor   = smoothstep(0.25, 2.0, motionPixels);

    // --- 3. 3x3 邻域采样（保留 RGB，供输入滤波与 clamp 盒共用）---
    // 顺序：[-1,-1][0,-1][1,-1][-1,0][0,0][1,0][-1,1][0,1][1,1]
    float3 rgbS[9];
    rgbS[0] = getBindlessTexture(kSceneColorHdrIndex).SampleLevel(input.uv + float2(-inputTexel.x, -inputTexel.y), 0).rgb;
    rgbS[1] = getBindlessTexture(kSceneColorHdrIndex).SampleLevel(input.uv + float2( 0.0,          -inputTexel.y), 0).rgb;
    rgbS[2] = getBindlessTexture(kSceneColorHdrIndex).SampleLevel(input.uv + float2( inputTexel.x, -inputTexel.y), 0).rgb;
    rgbS[3] = getBindlessTexture(kSceneColorHdrIndex).SampleLevel(input.uv + float2(-inputTexel.x,  0.0         ), 0).rgb;
    rgbS[4] = currentColor;
    rgbS[5] = getBindlessTexture(kSceneColorHdrIndex).SampleLevel(input.uv + float2( inputTexel.x,  0.0         ), 0).rgb;
    rgbS[6] = getBindlessTexture(kSceneColorHdrIndex).SampleLevel(input.uv + float2(-inputTexel.x,  inputTexel.y), 0).rgb;
    rgbS[7] = getBindlessTexture(kSceneColorHdrIndex).SampleLevel(input.uv + float2( 0.0,           inputTexel.y), 0).rgb;
    rgbS[8] = getBindlessTexture(kSceneColorHdrIndex).SampleLevel(input.uv + float2( inputTexel.x,  inputTexel.y), 0).rgb;

    // --- 4. filterInput：以 jitter 为中心的 Lanczos 核重建像素中心的“未抖动”当前值 ---
    // 本引擎 jitter 经 projection[2][0/1] 加偏移后，渲染图 R(p) = 真实场景 S(p + jitterPx)，
    // 故邻域样本 i 的真实位置为 offset_i + jitterPx，核权重 = lanczos(|offset_i + jitterPx|)。
    // 该滤波消除当前帧的亚像素抖动，是 clamp 盒与混合的稳定前提（Filament filterInput=true 默认开启）。
    float3 filteredRgb = currentColor;
    if(useFilterInput)
    {
        const float2 kOffsets[9] = {
            float2(-1.0, -1.0), float2(0.0, -1.0), float2(1.0, -1.0),
            float2(-1.0,  0.0), float2(0.0,  0.0), float2(1.0,  0.0),
            float2(-1.0,  1.0), float2(0.0,  1.0), float2(1.0,  1.0)
        };
        float3 acc  = float3(0, 0, 0);
        float  wsum = 0.0;
        [unroll]
        for(int i = 0; i < 9; ++i)
        {
            // Karis 亮度加权（UE4 tonemapped filtering）：核权重除以 (1+luma)，
            // 单像素 HDR 高光尖峰（specular firefly）在进入 clamp 盒/混合前被压制，
            // 而面积型高光（多像素一致亮）权重同比缩放、归一化后不受影响。
            const float3 c = rgbS[i];
            const float luma = dot(c, float3(0.299, 0.587, 0.114));
            const float w = taaLanczos(length(kOffsets[i] + jitterPx), 1.0) / (1.0 + luma);
            acc  += c * w;
            wsum += w;
        }
        filteredRgb = wsum > 1.0e-5 ? max(acc / wsum, 0.0) : currentColor;
    }

    // --- 5. YCoCg 空间 clamp 盒：圆角 3x3 AABB（必开）∩ Salvi 方差盒（可关）---
    // 在 tonemapped 域构建 clamp 盒，单帧高光尖峰被压制后不再拉高上界
    float3 s[9];
    [unroll]
    for(int i = 0; i < 9; ++i)
    {
        s[i] = rgbToYCoCg(taaTonemapRgb(max(rgbS[i], 0.0)));
    }
    float3 crossMin = min(s[4], min(min(s[1], s[3]), min(s[5], s[7])));
    float3 crossMax = max(s[4], max(max(s[1], s[3]), max(s[5], s[7])));
    float3 box9Min  = min(crossMin, min(min(s[0], s[2]), min(s[6], s[8])));
    float3 box9Max  = max(crossMax, max(max(s[0], s[2]), max(s[6], s[8])));
    float3 boxMin   = (crossMin + box9Min) * 0.5;
    float3 boxMax   = (crossMax + box9Max) * 0.5;
    if(useVarianceBox)
    {
        float3 m0 = s[4];
        float3 m1 = m0 * m0;
        [unroll]
        for(int i = 1; i < 9; i += 2)  // s[1],s[3],s[5],s[7] — 4 样本，合计 5 个
        {
            m0 += s[i];
            m1 += s[i] * s[i];
        }
        float3 mu    = m0 * (1.0 / 5.0);
        float3 sigma = sqrt(max(float3(0, 0, 0), m1 * (1.0 / 5.0) - mu * mu));
        // 只用 μ+σ 收紧上界（抗鬼影的关键方向）。μ-σ 抬升下界的前提是邻域
        // 近高斯分布；1px 竖线状单帧镜面尖峰使十字 5 样本 3/5 为亮（双峰），
        // μ-σ 高于暗历史，clamp 把历史强行抬亮（实测把 0.07 抬到 0.47），
        // 尖峰穿透所有抑制。下界仍由几何盒（圆角 3x3 AABB）提供。
        boxMax = min(boxMax, mu + sigma);
    }

    // --- 6. 精确盒裁剪（沿 history→filtered 方向，替代逐通道 clamp）---
    // clamp 盒已在 tonemapped 域，filteredRgb 与 historyRgb 同样先 tonemap 再进入 taaClipToBox
    float3 tonemappedFilteredYCoCg = rgbToYCoCg(taaTonemapRgb(max(filteredRgb, 0.0)));
    float3 clippedHistoryYCoCg     = taaClipToBox(boxMin, boxMax, tonemappedFilteredYCoCg,
                                                  rgbToYCoCg(taaTonemapRgb(max(historyRgb, 0.0))));
    float3 clampedHistory          = taaUntonemapRgb(yCoCgToRgb(clippedHistoryYCoCg));

    // --- 7. 越界置零 ---
    const bool historyOutOfBounds = historyUv.x < 0.0 || historyUv.y < 0.0
                                 || historyUv.x > 1.0 || historyUv.y > 1.0;
    float blendWeight = historyOutOfBounds ? 0.0 : saturate(postProcess.params5.z);
    // 运动感知：像素移动超过 0.25 px 时平滑降低历史权重，加速收敛到当前帧阴影
    blendWeight = lerp(blendWeight, 0.0, motionFactor);

    // --- 7.5 历史引导防火花：限制当前帧相对历史的单帧亮度增长率 ---
    // 亚像素细几何（布幔轮廓）随 jitter 相位翻转产生 1px 竖线状单帧镜面尖峰
    //（200~500× 背景亮度），该列 3x3 邻域自身含亮样本，clamp 盒无法拦截。
    // 以裁剪后历史亮度为基准设上限：尖峰被压制；真实变亮区域按每帧 ~4 倍
    // 几何收敛（全黑→满幅约 4 帧），静态场景下无副作用。
    // 仅对静止、shadow signal 未变化的像素生效。旧阴影历史不得限制
    // 新亮帧，否则 history=0.05 会把 current=1.0 压到约 0.25。
    if(!historyOutOfBounds && motionPixels < 0.5)
    {
        if(shadowReactiveFactor <= 0.0)
        {
            const float kFireflyRatio  = 4.0;
            const float kFireflyOffset = 0.05;
            const float lumaFiltered = luminance(filteredRgb);
            const float lumaCap = luminance(clampedHistory) * kFireflyRatio + kFireflyOffset;
            if(lumaFiltered > lumaCap)
            {
                filteredRgb *= lumaCap / max(lumaFiltered, 1.0e-5);
            }
        }
    }

    // --- 8. tonemap 包夹混合（当前帧用滤波后的值）---
    // clampedHistory 已经历 tonemapped 域裁剪后 taaUntonemapRgb 回线性，此处再次 tonemap 进入混合域——与 Filament 路径一致
    float3 tonemappedCurrent = taaTonemapRgb(max(filteredRgb, 0.0));
    float3 tonemappedHistory = taaTonemapRgb(max(clampedHistory, 0.0));

    // --- 9. Lottes 抗闪烁（可选，默认关闭对齐 Filament preventFlickering=false）---
    // Filament 中 alpha 是当前帧权重，亮度差越大 alpha 越小 → 越倒向稳定的历史。
    // 此处 blendWeight 是历史权重，等价变换：historyWeight = 1 - currentWeight * diff²。
    if(useLottes && !historyOutOfBounds && motionPixels < 0.5)
    {
        float lumaC = tonemappedCurrent.x + tonemappedCurrent.y * 2.0 + tonemappedCurrent.z;
        float lumaH = tonemappedHistory.x + tonemappedHistory.y * 2.0 + tonemappedHistory.z;
        float lumaDiff = 1.0 - abs(lumaC - lumaH) / (0.001 + max(lumaC, lumaH));
        blendWeight = 1.0 - (1.0 - blendWeight) * lumaDiff * lumaDiff;
    }

    // This is deliberately the final history-weight mutation. Shadow visibility
    // is not transported by receiver velocity, and no later heuristic may restore
    // rejected history. shadowReactiveFactor==1 therefore guarantees weight==0.
    blendWeight *= 1.0 - shadowReactiveFactor;

    // --- 10. 混合 + untonemap ---
    float3 mixed    = lerp(tonemappedCurrent, tonemappedHistory, blendWeight);
    float3 resolved = taaUntonemapRgb(mixed);

    // Preserve the current frame's shadow signal in history alpha. Post/Bloom
    // consume RGB only, so RGBA16F layout and no-post color behavior are unchanged.
    return float4(max(resolved, 0.0), currentShadowSignal);
}
