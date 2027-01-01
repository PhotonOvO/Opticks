#include "../../shaders/grass_lane.h"
#include <array>
#include <cstdint>
#include <vector>

// The software raster and resolve must address the same pixel even if the
// scissor starts in the middle of a block and the extent needs padding.
static bool check(uint32_t width, uint32_t height)
{
    using namespace demo::grass;
    const uint32_t pitch = grassBlockPitch(width);
    const uint32_t rows = grassBlockRows(height);
    if (pitch < width || pitch >= width + 8 || rows < height || rows >= height + 4)
        return false;
    std::vector<bool> used(pitch * rows);
    for (uint32_t y = 0; y < rows; ++y)
    {
        const uint32_t start = grassBlockFirstRow(y) * pitch;
        if (start != (y / 4) * 4 * pitch)
            return false;
        for (uint32_t x = 0; x < pitch; ++x)
        {
            const uint32_t addr = grassBlockIndex(x, y, pitch);
            const uint32_t tile = (y / 4) * (pitch / 8) + x / 8;
            if (addr >= used.size() || addr < start || used[addr] ||
                addr != tile * 32 + (y % 4) * 8 + (x % 8))
                return false;
            used[addr] = true;
        }
    }
    return true;
}

int main()
{
    for (uint32_t width : std::array{1u, 7u, 8u, 9u, 1279u, 1280u, 1920u})
        for (uint32_t height : std::array{1u, 3u, 4u, 5u, 719u, 720u, 1080u})
            if (!check(width, height)) return 1;
    return 0;
}
