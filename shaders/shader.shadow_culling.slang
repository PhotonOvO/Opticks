#include "shader_io.h"

[[vk::binding(0, 0)]]
StructuredBuffer<ShadowCullObject> shadowCullObjects;

[[vk::binding(1, 0)]]
RWStructuredBuffer<GPUCullIndirectCommand> shadowIndirectCommands;

[[vk::push_constant]]
ConstantBuffer<ShadowCullPushConstants> shadowCullPushConstants;

bool isInsideShadowFrustum(float3 center, float radius, uint instance)
{
#ifdef HMOBILE_CINEMATIC
    const uint3 q = uint3(instance, instance >> 10, instance >> 20) & 1023u;
    const float3 extent = float3(q) * (radius / 1023.0);
#endif
    for(uint planeIndex = 0; planeIndex < uint(LGPUCullingFrustumPlaneCount); ++planeIndex)
    {
        const float4 plane = shadowCullPushConstants.frustumPlanes[planeIndex];
        const float distanceToPlane = dot(plane.xyz, center) + plane.w;
        float support = radius;
#ifdef HMOBILE_CINEMATIC
        // Preserve the original plane guard. The extra 12 cm covers the
        // largest groveWind offset and floating-point reconstruction error.
        if((instance & 0x80000000u) != 0u)
            support = min(radius, dot(abs(plane.xyz), extent) + 0.12);
#endif
        if(distanceToPlane < -support)
        {
            return false;
        }
    }
    return true;
}

[numthreads(LGPUCullingThreadCount, 1, 1)]
[shader("compute")]
void shadowCullingMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
#ifdef MGIP_DYNAMIC_CSM
    const bool dynamicLayer = shadowCullPushConstants.dynamicLayer != 0u;
    const uint objectIndex = dynamicLayer ? shadowCullPushConstants.dynamicCasterIndex : dispatchThreadId.x;
    if (dynamicLayer && dispatchThreadId.x != 0u) return;
#else
    const uint objectIndex = dispatchThreadId.x;
#endif
    if(objectIndex >= shadowCullPushConstants.objectCount)
    {
        return;
    }

    const ShadowCullObject objectData = shadowCullObjects[objectIndex];
    GPUCullIndirectCommand command;
#ifdef DEMO_D3D12
    command.drawIndex = objectData.firstInstance;
#endif
    command.indexCount = objectData.indexCount;
    command.instanceCount = 0u;
    command.firstIndex = objectData.firstIndex;
    command.vertexOffset = objectData.vertexOffset;
#ifdef HMOBILE_CINEMATIC
    // CullingStreams packs the half extent in the redundant instance word.
    command.firstInstance = objectIndex;
#else
    command.firstInstance = objectData.firstInstance;
#endif

    if(isInsideShadowFrustum(objectData.sphereCenterRadius.xyz, max(objectData.sphereCenterRadius.w, 0.0), objectData.firstInstance))
    {
        command.instanceCount = 1u;
    }

#ifdef MGIP_DYNAMIC_CSM
    if (objectIndex == shadowCullPushConstants.dynamicCasterIndex)
        command.instanceCount = dynamicLayer ? 1u : 0u;
    shadowIndirectCommands[dynamicLayer ? 0u : objectIndex] = command;
#else
    shadowIndirectCommands[objectIndex] = command;
#endif
}
