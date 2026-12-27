#include "shader_io.h"

[[vk::binding(0, 0)]]
RWStructuredBuffer<uint> sortKeys;

[[vk::binding(1, 0)]]
RWStructuredBuffer<uint> sortValues;

[[vk::push_constant]]
BitonicSortPushConstants pushConstants;

#ifdef HMOBILE_APPLE_TILE
#include "visibility_sort_limits.h"
groupshared uint2 localDraws[HMOBILE_LOCAL_SORT_CAPACITY];

void sortLocalDraws(uint lane)
{
    const uint count = pushConstants.elementCount;
    for(uint i = lane; i < count; i += 64u)
        localDraws[i] = uint2(sortKeys[i], sortValues[i]);
    GroupMemoryBarrierWithGroupSync();

    // Each pair is owned by exactly one lane. Use the same network and
    // strict comparison as the multi-dispatch path, including padding and ties.
    for(uint level = 2u; level <= count; level <<= 1u)
    {
        for(uint mask = level >> 1u; mask != 0u; mask >>= 1u)
        {
            for(uint pair = lane; pair < (count >> 1u); pair += 64u)
            {
                uint lo = pair + (pair & ~(mask - 1u));
                uint hi = lo + mask;
                uint2 a = localDraws[lo];
                uint2 b = localDraws[hi];
                bool ascending = ((lo & level) == 0u) ^ (pushConstants.descending != 0u);
                if(ascending ? a.x > b.x : a.x < b.x)
                {
                    localDraws[lo] = b;
                    localDraws[hi] = a;
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
    for(uint i = lane; i < count; i += 64u)
    {
        sortKeys[i] = localDraws[i].x;
        sortValues[i] = localDraws[i].y;
    }
}
#endif

[numthreads(64, 1, 1)]
[shader("compute")]
void bitonicSortMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint index = dispatchThreadId.x;
#ifdef HMOBILE_APPLE_TILE
    // A zero mask requests the whole network in one workgroup. Even
    // lanes beyond the draw count must participate in every barrier.
    if(pushConstants.levelMask == 0u)
    {
        sortLocalDraws(index);
        return;
    }
#endif
    if(index >= pushConstants.elementCount)
    {
        return;
    }

    const uint partnerIndex = index ^ pushConstants.levelMask;
    if(partnerIndex <= index || partnerIndex >= pushConstants.elementCount)
    {
        return;
    }

    const bool ascendingForBlock =
        ((index & pushConstants.level) == 0u) ^ (pushConstants.descending != 0u);

    const uint leftKey = sortKeys[index];
    const uint rightKey = sortKeys[partnerIndex];
    const bool keysOutOfOrder = ascendingForBlock ? (leftKey > rightKey) : (leftKey < rightKey);
    if(!keysOutOfOrder)
    {
        return;
    }

    const uint leftValue = sortValues[index];
    sortKeys[index] = rightKey;
    sortValues[index] = sortValues[partnerIndex];
    sortKeys[partnerIndex] = leftKey;
    sortValues[partnerIndex] = leftValue;
}
