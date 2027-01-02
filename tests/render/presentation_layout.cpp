#include "../../src/render/features/PostProcess/PresentationLayout.h"
#include <array>
#include <cstdint>

namespace
{
using demo::rhi::Extent2D;
using demo::rhi::PresentRotation;

// The swapchain blit fits the logical viewport first, then rotates the
// fitted rectangle. The direct path must sample the very same texel.
bool test(Extent2D source, uint32_t padding, PresentRotation rotation)
{
    const Extent2D logical{source.width, source.height + padding};
    const auto layout = demo::presentationLayout(source, logical, rotation);
    const auto& rect = layout.content;
    if (rect.offset.x < 0 || rect.offset.y < 0 ||
        rect.offset.x + rect.extent.width > layout.image.width ||
        rect.offset.y + rect.extent.height > layout.image.height)
        return false;
    if (rotation == PresentRotation::identity)
        return layout.image.width == logical.width && layout.image.height == logical.height &&
               rect.offset.x == 0 && uint32_t(rect.offset.y) == padding / 2 &&
               rect.extent.width == source.width && rect.extent.height == source.height;
    if (layout.image.width != logical.height || layout.image.height != logical.width ||
        rect.extent.width != source.height || rect.extent.height != source.width)
        return false;
    const bool cw = rotation == PresentRotation::clockwise90;
    for (uint32_t y = 0; y < source.height; ++y)
        for (uint32_t x = 0; x < source.width; ++x)
        {
            const auto screenY = padding / 2 + y;
            const auto dstX = cw ? logical.height - 1 - screenY : screenY;
            const auto dstY = cw ? x : logical.width - 1 - x;
            const auto u = dstX - rect.offset.x;
            const auto v = dstY - rect.offset.y;
            if (u >= rect.extent.width || v >= rect.extent.height ||
                (cw ? v : source.width - 1 - v) != x ||
                (cw ? source.height - 1 - u : u) != y)
                return false;
        }
    return true;
}
}

int main()
{
    for (auto rotation : {PresentRotation::identity, PresentRotation::clockwise90,
                          PresentRotation::clockwise270})
        for (auto extent : std::array{Extent2D{1, 1}, Extent2D{3, 7}, Extent2D{1279, 719},
                                      Extent2D{1280, 720}, Extent2D{1920, 1080}})
            for (auto pad : {0u, 1u, 2u, 79u, 80u, 81u})
                if (!test(extent, pad, rotation)) return 1;
    return 0;
}
