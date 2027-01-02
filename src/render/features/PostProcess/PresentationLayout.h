#pragma once

#include "../../../rhi/RHITypes.h"

namespace demo
{
    struct PresentationLayout
    {
        rhi::Extent2D image;
        rhi::Rect2D content;
    };

    // Called only after FinalColor has verified a 1:1 horizontal fit.
    // Rotate the fitted logical rectangle as well as its texture coordinates.
    constexpr PresentationLayout presentationLayout(rhi::Extent2D source, rhi::Extent2D window,
                                                     rhi::PresentRotation rotation)
    {
        const auto padding = window.height - source.height;
        const auto top = padding / 2u;
        if (rotation == rhi::PresentRotation::identity)
            return {window, {{0, static_cast<int32_t>(top)}, source}};

        const auto left = rotation == rhi::PresentRotation::clockwise90 ? padding - top : top;
        return {{window.height, window.width},
                {{static_cast<int32_t>(left), 0}, {source.height, source.width}}};
    }
} // namespace demo
