// Metal inline ray queries for the Flax irradiance and visibility atlases.
// The hit normal, UV and material use the same GPU scene as screen-space RTGI.
#include "shader_io.h"
#include "flax_ddgi_common.slang"
#include "rt_common.slang"

Texture2D<float4> probesData DEMO_REGISTER(t0);
StructuredBuffer<FlaxDDGIData> ddgiData DEMO_REGISTER(t4);
Texture2D<float4> environmentTex DEMO_REGISTER(t6);
Sampler2D<float4> historyData DEMO_REGISTER(t7);
Sampler2D<float4> historyDistance DEMO_REGISTER(t8);
Sampler2D<float4> historyIrradiance DEMO_REGISTER(t9);
RaytracingAccelerationStructure sceneAS DEMO_REGISTER(t10);
StructuredBuffer<RTInstance> instances DEMO_REGISTER(t11);
ByteAddressBuffer vertices DEMO_REGISTER(t12);
ByteAddressBuffer indices DEMO_REGISTER(t13);
StructuredBuffer<RTMaterialData> materials DEMO_REGISTER(t14);
Texture2D<float4> textures[kRTBindlessMaterialTextureCapacity] DEMO_REGISTER(t16);
SamplerState linearSampler DEMO_REGISTER(s0);
RWStructuredBuffer<uint> activeProbes DEMO_REGISTER(u0);
RWTexture2D<float4> probesTrace DEMO_REGISTER(u1);

static FlaxDDGIData ddgi = ddgiData[0];
struct FlaxDDGICascadePush
{
    uint cascadeIndex;
    uint textureCount;
    uint multiBounce;
};
[[vk::push_constant]] ConstantBuffer<FlaxDDGICascadePush> cascadePush;
static const float kFlaxDDGITwoPi = 6.28318530718f;
static const uint kRayGroupSize = 64;

float4 materialSample(int index, float2 uv, float mip)
{
    if (index < 0 || uint(index) >= cascadePush.textureCount)
        return float4(1,1,1,1);
    return textures[NonUniformResourceIndex(uint(index))].SampleLevel(linearSampler, uv, mip);
}

bool acceptCandidate(uint id, uint primitive, float2 bary)
{
    RTMaterialData mat = materials[id];
    uint mode = uint(mat.alphaAndWorkflow.y + 0.5f);
    if (mode == 0u) return true;
    if (mode == 2u) return false;
    float2 uv = rtInterpolateUV(instances[id], primitive, bary, vertices, indices);
    return mat.baseColorFactor.a * materialSample(mat.textureIndices0.x, uv, 1.0f).a
        >= mat.alphaAndWorkflow.x;
}

bool visibleToLight(float3 position, float3 normal, float3 direction, float distance, float bias)
{
    if (distance <= bias) return true;
    RayDesc ray;
    ray.Origin = position + bias * normal;
    ray.Direction = direction;
    ray.TMin = bias * 0.25f;
    ray.TMax = distance;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(sceneAS, RAY_FLAG_NONE, 0xff, ray);
    while (q.Proceed())
    {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            acceptCandidate(q.CandidateInstanceID(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics()))
            q.CommitNonOpaqueTriangleHit();
    }
    return q.CommittedStatus() == COMMITTED_NOTHING;
}

float2 flaxDirectionToEquirectUV(float3 direction)
{
    float3 d = normalize(direction);
    float u = atan2(d.z, d.x) / kFlaxDDGITwoPi + 0.5f;
    float v = asin(clamp(d.y, -1.0f, 1.0f)) / kFlaxDDGIPi + 0.5f;
    return float2(u, 1.0f - v);
}

float3 evaluateFlaxRadianceSources(float3 hitPosition, float3 hitNormal,
                                   float shadowBias)
{
    float3 incomingRadiance = float3(0, 0, 0);
    uint sourceCount = min(ddgi.radianceSourceParams.x,
                           uint(LFlaxDDGIMaxRadianceSources));
    for (uint sourceIndex = 0; sourceIndex < sourceCount; ++sourceIndex)
    {
        FlaxDDGIRadianceSource source = ddgi.radianceSources[sourceIndex];
        uint sourceType = uint(source.colorAndType.w + 0.5f);

        float3 toLight = source.positionAndRange.xyz - hitPosition;
        float distanceToLight = length(toLight);
        float sourceRange = max(source.positionAndRange.w, 0.001f);
        if (distanceToLight >= sourceRange)
            continue;

        float3 lightDirection = toLight / max(distanceToLight, 0.001f);
        float attenuation = flaxWindowedInverseSquare(distanceToLight, sourceRange);

        if (sourceType == LFlaxRadianceSourceSpot)
        {
            float coneCos = dot(-lightDirection, normalize(source.directionAndCone.xyz));
            float outerCos = source.directionAndCone.w;
            attenuation *= smoothstep(outerCos, min(outerCos + 0.08f, 1.0f), coneCos);
        }

        float nDotL = saturate(dot(hitNormal, lightDirection));
        if (nDotL <= 0.0f || !visibleToLight(
                hitPosition, hitNormal, lightDirection,
                max(distanceToLight - shadowBias, 0.0f), shadowBias))
            continue;
        incomingRadiance += source.colorAndType.rgb * (attenuation * nDotL);
    }
    return incomingRadiance;
}

[numthreads(kRayGroupSize, 1, 1)]
void CS_TraceRays(uint3 groupId : SV_GroupID,
                  uint3 groupThreadId : SV_GroupThreadID)
{
    uint updateSlot = groupId.x;
    uint cascadeIndex = min(cascadePush.cascadeIndex, ddgi.probesCounts.w - 1u);
    uint probeIndex;
    uint requiredState;
    if (!getProbeUpdateSelection(
            ddgi, activeProbes, cascadeIndex, updateSlot, probeIndex, requiredState)) return;
    uint3 probeCoords = getProbeCoords(ddgi, probeIndex);
    uint scrolledIdx = getScrollingProbeIndex(ddgi, cascadeIndex, probeCoords);
    uint2 dataCoord = getProbeTexelCoords(ddgi, cascadeIndex, scrolledIdx);
    float3 probeWorldPos = getProbeWorldPosition(ddgi, cascadeIndex, probeCoords);

    // Read probe data for relocation offset
    float4 pd = probesData.Load(int3(dataCoord, 0));
    if (!probeMatchesUpdateState(pd, requiredState))
        return;
    float3 probePos = probeWorldPos + pd.xyz * ddgi.probesOriginAndSpacing[cascadeIndex].w;
    const float distanceLimit = flaxProbeDistanceLimit(ddgi, cascadeIndex);
    const float bias = 0.002f;
    uint raysPerProbe = uint(ddgi.viewPos.w);
    for (uint r = groupThreadId.x; r < raysPerProbe; r += kRayGroupSize)
    {
        RayDesc ray;
        ray.Direction = flaxSphericalFibonacci(float(r), float(raysPerProbe));
        ray.Origin = probePos;
        ray.TMin = bias;
        ray.TMax = ddgi.rayMaxDistance;
        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(sceneAS, RAY_FLAG_NONE, 0xff, ray);
        while (q.Proceed())
        {
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
                acceptCandidate(q.CandidateInstanceID(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics()))
                q.CommitNonOpaqueTriangleHit();
        }

        float storedDistance = distanceLimit;
        float3 radiance;
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
            float t = q.CommittedRayT();
            uint id = q.CommittedInstanceID();
            RTMaterialData mat = materials[id];
            // Detect opaque architectural wall backfaces (skip alpha-tested foliage cards).
            // Encode backface hit distance as negative t (RTXGI convention) with zero radiance
            // so CS_UpdateIrradiance can relocate probes out of walls and deactivate trapped ones.
            bool isOpaque = uint(mat.alphaAndWorkflow.y + 0.5f) == 0u;
            if (isOpaque && !q.CommittedTriangleFrontFace())
            {
                probesTrace[uint2(r, updateSlot)] = float4(0.0f, 0.0f, 0.0f, -max(t, 1.0e-4f));
                continue;
            }
            storedDistance = min(t, distanceLimit);
            float3 position = probePos + ray.Direction * t;
            float3 normal;
            float2 uv;
            rtInterpolateNormalAndUV(instances[id], q.CommittedPrimitiveIndex(),
                q.CommittedTriangleBarycentrics(), ray.Direction, vertices, indices, normal, uv);
            float mip = rtComputeRayConeMip(t, 0.75f);
            float3 albedo = mat.baseColorFactor.rgb * materialSample(mat.textureIndices0.x, uv, mip).rgb;
            float metallic = mat.alphaAndWorkflow.z == 1.0f ? 0.0f :
                mat.pbrFactors.x * materialSample(mat.textureIndices0.z, uv, mip).b;
            float3 emitted = mat.emissiveFactor.rgb * mat.emissiveFactor.w *
                materialSample(mat.textureIndices1.x, uv, mip).rgb;
            float3 light = evaluateFlaxRadianceSources(position, normal, bias);
            float3 sunDir = ddgi.sceneLightDirection.xyz;
            float cosine = saturate(dot(normal, sunDir));
            if (cosine > 0 && any(ddgi.sceneLightColor.rgb > 0) &&
                visibleToLight(position, normal, sunDir, ddgi.rayMaxDistance, bias))
                light += ddgi.sceneLightColor.rgb * cosine;
            float3 diffuse = saturate(albedo) * (1.0f - saturate(metallic));
            if (cascadePush.multiBounce != 0u && any(diffuse > 0.0f))
            {
                // Reuse last frame's incident irradiance with physical unit weight
                // (surface albedo * (1 - metallic) / PI already enforces energy conservation).
                float3 bounced = sampleFlaxDDGIIrradiance(
                    ddgi, historyData, historyDistance, historyIrradiance,
                    position, normal, -ray.Direction, ddgi.environmentParams.z, ddgi.environmentParams.w, 1.0f,
                    0u, int(cascadeIndex));
                if (all(isfinite(bounced)))
                    light += max(bounced, float3(0,0,0));
            }
            radiance = emitted + light * diffuse / kFlaxDDGIPi;
        }
        else
        {
            // Sample a cone-filtered sky mip matching the 4*pi / raysPerProbe solid angle
            // of a 64-ray DDGI probe so tiny HDRI sun disks do not alias/drop energy.
            radiance = ddgi.environmentParams.x > 0.5f
                ? max(environmentTex.SampleLevel(linearSampler,
                    flaxDirectionToEquirectUV(ray.Direction), 5.0f).rgb, 0) * ddgi.environmentParams.y
                : ddgi.fallbackIrradiance.rgb / kFlaxDDGIPi;
        }
        probesTrace[uint2(r, updateSlot)] = float4(radiance, storedDistance);
    }
}
