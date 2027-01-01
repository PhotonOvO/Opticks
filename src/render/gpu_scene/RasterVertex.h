#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace demo::raster_vertex
{
    // The asset, simplifier and independent shadow buffer keep the 48-byte layout.
    inline constexpr uint32_t sourceStride = 48;
#ifdef MGIP_RASTER_LOD
    inline constexpr uint32_t stride = 40;

    // Keep UVs and all four tangent lanes bit-exact. Animated meshes carry
    // joint indices and weights in these lanes, including the previous pose.
    inline void pack(uint8_t* dst, const uint8_t* src)
    {
        float n[3];
        std::memcpy(n, src + 12, sizeof(n));
        const float l1 = std::abs(n[0]) + std::abs(n[1]) + std::abs(n[2]);
        const bool valid = l1 > 0 && std::isfinite(l1);
        float x = valid ? n[0] / l1 : 0.0f;
        float y = valid ? n[1] / l1 : 0.0f;
        if (valid && n[2] < 0)
        {
            const float u = std::copysign(1.0f - std::abs(y), x);
            y = std::copysign(1.0f - std::abs(x), y);
            x = u;
        }
        const int16_t oct[2] = {int16_t(std::round(x * 32767.0f)), int16_t(std::round(y * 32767.0f))};
        std::memcpy(dst, src, 12);
        std::memcpy(dst + 12, oct, sizeof(oct));
        std::memcpy(dst + 16, src + 24, 24);
    }
#else
    inline constexpr uint32_t stride = sourceStride;
#endif

    inline void copy(void* destination, const uint8_t* source, std::size_t count)
    {
#ifdef MGIP_RASTER_LOD
        auto* dst = static_cast<uint8_t*>(destination);
        for (std::size_t i = 0; i < count; ++i)
            pack(dst + i * stride, source + i * sourceStride);
#else
        std::memcpy(destination, source, count * stride);
#endif
    }
}
