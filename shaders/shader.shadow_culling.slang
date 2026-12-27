#include "shader_io.h"

[[vk::binding(0, 0)]]
StructuredBuffer<ShadowCullObject> shadowCullObjects;

[[vk::binding(1, 0)]]
RWStructuredBuffer<GPUCullIndirectCommand> shadowIndirectCommands;

[[vk::push_constant]]
ConstantBuffer<ShadowCullPushConstants> shadowCullPushConstants;

bool isInsideShadowFrustum(float3 center, float radius)
{
    for(uint planeIndex = 0; planeIndex < uint(LGPUCullingFrustumPlaneCount); ++planeIndex)
    {
        const float4 plane = shadowCullPushConstants.frustumPlanes[planeIndex];
        const float distanceToPlane = dot(plane.xyz, center) + plane.w;
        if(distanceToPlane < -radius)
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
    command.firstInstance = objectData.firstInstance;

#ifdef MGIP_DYNAMIC_CSM
    // Animated bounds are fitted separately. Never cull the actor against its bind pose.
    if (objectIndex == shadowCullPushConstants.dynamicCasterIndex)
        command.instanceCount = dynamicLayer ? 1u : 0u;
    else
#endif
    if(isInsideShadowFrustum(objectData.sphereCenterRadius.xyz, max(objectData.sphereCenterRadius.w, 0.0)))
    {
        command.instanceCount = 1u;
    }

#ifdef MGIP_DYNAMIC_CSM
    shadowIndirectCommands[dynamicLayer ? 0u : objectIndex] = command;
#else
    shadowIndirectCommands[objectIndex] = command;
#endif
}
