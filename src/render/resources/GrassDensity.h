#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <glm/geometric.hpp>
#include <glm/matrix.hpp>
#include <glm/vec4.hpp>
#include "../../../shaders/grass_lane.h"

namespace demo::grass {
// Each tier is a subset of the previous one. Remove a batch of lanes only
// once their height has faded to zero. Distances are horizontal metres.
inline constexpr glm::vec4 distances{4.5f, 7.f, 13.f, 54.f};

// Reject entire patches before projecting their individual seeds. The
// support radius of a sphere against clip plane w +/- axis must include
// variation in w, especially for patches straddling the camera.
struct ClipGuard {
    static constexpr float marginX = 1.1f, marginY = 1.5f;
    float radiusX, radiusY;

    explicit ClipGuard(const glm::mat4& vp)
    {
        const auto rows = glm::transpose(vp);
        const glm::vec3 w(rows[3]);
        const auto support = [w](glm::vec3 axis) {
            return std::max(glm::length(w+axis), glm::length(w-axis));
        };
        radiusX = support(glm::vec3(rows[0]));
        radiusY = support(glm::vec3(rows[1]));
    }

    bool outside(const glm::vec4& clip, float radius = 0.f) const
    {
        return std::abs(clip.x) > clip.w + marginX + radius*radiusX ||
               std::abs(clip.y) > clip.w + marginY + radius*radiusY;
    }
};

inline unsigned tier(float distanceSquared)
{
    return distanceSquared < distances.y*distances.y ? 0u :
           distanceSquared < distances.z*distances.z ? 1u : 2u;
}

// Work offsets in threads, followed by the seed index of the far tier.
inline glm::uvec4 workLayout(uint32_t closeCount, uint32_t middleCount, uint32_t farCount)
{
    const uint32_t middle = closeCount * 64u;
    const uint32_t farOffset = middle + middleCount * 16u;
    return {middle, farOffset, farOffset + farCount * distantBladeCount, closeCount + middleCount};
}
} // namespace demo::grass
