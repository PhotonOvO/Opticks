#pragma once

#include <cstring>
#include <span>

namespace demo::fixed_world
{
    // This is a proof for a whole indirect stream, including culled records.
    // A skinned draw can still have different local positions at the two poses.
    template<class Records>
    bool stationary(const Records& draws)
    {
        if (draws.empty()) return false;
        for (const auto& draw : draws)
            if (std::memcmp(&draw.modelMatrix, &draw.prevModelMatrix, sizeof(draw.modelMatrix)) != 0)
                return false;
        return true;
    }

    // Positive heights above 2 encode grass tips. Negative SKN1 tags are legal.
    inline bool noCardTips(std::span<const float> tangents)
    {
        if (tangents.size() % 4 != 0) return false;
        for (std::size_t i = 3; i < tangents.size(); i += 4)
            if (!(tangents[i] <= 2.0f)) return false;
        return true;
    }
}
