#pragma once

#ifdef MGIP_OPAQUE_PROBE
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <sys/system_properties.h>

namespace demo::opaque_probe
{
    inline constexpr uint32_t splitSweep = 36;

    // Both the indirect stream and the graphics pipeline must see the same
    // selection for the lifetime of the process, even on an activity restart.
    inline uint32_t selection()
    {
        static const uint32_t mode = [] {
            char value[PROP_VALUE_MAX]{};
            const auto size = __system_property_get("debug.mgip.p0", value);
            uint32_t parsed = 0;
            const auto result = std::from_chars(value, value + size, parsed);
            return result.ec == std::errc{} && result.ptr == value + size && parsed <= splitSweep ? parsed : 0u;
        }();
        return mode;
    }

    inline constexpr std::array<uint32_t, 9> frontEndOrder{26, 27, 28, 29, 30, 31, 32, 15, 14};
    inline constexpr std::array<uint32_t, 9> uniformOrder{0, 1, 2, 3, 4, 5, 6, 7, 9};

    inline constexpr size_t slot(uint64_t frame, size_t count)
    {
        const auto phase = size_t(frame % count);
        return (frame / count) % 2 ? count - 1 - phase : phase;
    }

    // Four modes twice per block, mirrored around the midpoint. Rotate the
    // permutation to avoid permanently associating a mode with one jitter phase.
    inline constexpr uint32_t splitMode(uint64_t frame)
    {
        const auto phase = uint32_t((frame + 7u) % 8u);
        const auto block = uint32_t((frame + 7u) / 8u);
        return (phase < 4u ? phase : 7u - phase) ^ ((block * 2654435769u) >> 30u);
    }

    inline float frontEndControl(uint64_t frame)
    {
        auto mode = selection();
        if (mode == splitSweep)
            return float(splitSweep + splitMode(frame));
        if (mode == 33)
            mode = frontEndOrder[slot(frame, frontEndOrder.size())];
        return mode >= 26 && mode <= 32 ? float(mode) : 0.0f;
    }
}
#endif
