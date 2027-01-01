#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>

namespace demo::raster_indices
{
    constexpr bool fits16(uint32_t vertexCount) { return vertexCount <= 65536u; }

    // firstIndex is measured in elements. Only the end of the entire mesh
    // (source + derived LODs + occluders) may be padded for buffer copies.
    constexpr uint64_t bytes(uint64_t count, bool compact)
    {
        return compact ? ((count + 1) / 2) * 4 : count * 4;
    }

    struct Packet
    {
        std::span<const uint32_t> source;
        std::span<const uint32_t> derived;
        uint32_t vertexCount;
        bool compact;

        [[nodiscard]] size_t size() const
        {
            return static_cast<size_t>(bytes(source.size() + derived.size(), compact));
        }

        void write(void* dst) const
        {
            auto* out = static_cast<std::byte*>(dst);
            if (!compact)
            {
                if (!source.empty()) std::memcpy(out, source.data(), source.size_bytes());
                if (!derived.empty()) std::memcpy(out + source.size_bytes(), derived.data(), derived.size_bytes());
                return;
            }
            if (!fits16(vertexCount))
                throw std::out_of_range("Mesh does not fit a 16-bit playback index buffer");
            const auto append = [&](std::span<const uint32_t> indices) {
                for (uint32_t index : indices)
                {
                    if (index >= vertexCount) throw std::out_of_range("Invalid local raster vertex index");
                    const auto value = static_cast<uint16_t>(index);
                    std::memcpy(out, &value, sizeof(value));
                    out += sizeof(value);
                }
            };
            append(source);
            append(derived);
            if ((source.size() + derived.size()) & 1u) std::memset(out, 0, 2);
        }
    };
}
