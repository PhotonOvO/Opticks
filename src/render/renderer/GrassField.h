#pragma once
#include <cstdint>

namespace demo
{
    // One square metre. The 6x6 half4 samples share a border with neighbouring
    // tiles and store terrain height, planting margin, blade growth and tint.
    struct alignas(16) GrassTile
    {
        float x, centerY, z, radius;
        uint16_t field[36][4];
    };
    static_assert(sizeof(GrassTile) == 304);
}
