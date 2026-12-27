#pragma once

// Shared by the CPU dispatch layout, shader and host-side coverage tests.
#ifdef __cplusplus
#include <cstdint>
namespace demo::grass {
using uint = uint32_t;
#endif

static const uint distantBladeCount = 6u;

struct GrassLane
{
    uint cell;
    uint index;
};

// Classify the same six blades at all distances so they keep their full
// height and motion while the other ten fade out.
static inline uint grassBladeTier(uint index)
{
    return (index < 4u || index == 12u || index == 15u) ? 2u : index < 16u ? 1u : 0u;
}

// Keep the original four quadrants and two diagonally separated samples
// from the 4x4 tier. A clump may span a workgroup boundary.
static inline GrassLane decodeGrassLane(uint task, uint middleStart, uint distantStart, uint distantCell)
{
    GrassLane blade;
    if (task >= distantStart)
    {
        uint offset = task - distantStart;
        uint groupIndex = offset / distantBladeCount;
        uint sampleIndex = offset - groupIndex * distantBladeCount;
        blade.cell = distantCell + groupIndex;
        blade.index = sampleIndex < 4u ? sampleIndex : (sampleIndex == 4u ? 12u : 15u);
    }
    else if (task >= middleStart)
    {
        blade.cell = (middleStart >> 6) + ((task-middleStart) >> 4);
        blade.index = (task-middleStart) & 15u;
    }
    else
    {
        blade.cell = task >> 6;
        blade.index = task & 63u;
    }
    return blade;
}

#ifdef __cplusplus
} // namespace demo::grass
#endif
