#include "../../src/render/gpu_scene/RasterIndices.h"

#include <array>
#include <iostream>

int main()
{
    using namespace demo::raster_indices;
    static_assert(fits16(65536) && !fits16(65537));
    static_assert(bytes(3, true) == 8 && bytes(6, true) == 12 && bytes(3, false) == 12);
    static_assert(bytes(1ull << 32, true) == 1ull << 33);
    constexpr std::array<uint32_t, 3> source{1, 0, 65535};
    constexpr std::array<uint32_t, 6> levels{4, 2, 3, 0, 1, 2};
    for (size_t n : {0u, 3u, 6u})
    {
        for (bool compact : {false, true})
        {
            std::array<uint8_t, 40> buffer;
            buffer.fill(0xaa);
            Packet packet{source, std::span(levels).first(n), 65536, compact};
            const size_t stride = compact ? 2 : 4;
            packet.write(buffer.data());
            for (size_t i = 0; i < 3 + n; ++i)
            {
                uint32_t value = 0;
                std::memcpy(&value, buffer.data() + i * stride, stride);
                if (value != (i < 3 ? source[i] : levels[i - 3])) return 1;
            }
            if (packet.size() % 4 || packet.size() < (3 + n) * stride) return 2;
            for (size_t i = (3 + n) * stride; i < buffer.size(); ++i)
                if (buffer[i] != (i < packet.size() ? 0 : 0xaa)) return 3;
        }
    }
    for (auto invalid : {Packet{source, {}, 65537, true}, Packet{source, {}, 65535, true},
                         Packet{levels, source, 5, true}})
    {
        std::array<uint8_t, 40> buffer{};
        try { invalid.write(buffer.data()); return 4; }
        catch (const std::out_of_range&) {}
    }
    std::cout << "Mobile raster index packing passed\n";
}
