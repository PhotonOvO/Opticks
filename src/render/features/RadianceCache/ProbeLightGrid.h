#pragma once

#include <cstddef>
#include <cstdint>
#include "../../resources/ShaderInterop.h"
#include "../../../../shaders/ddgi_rt_light_grid.h"
#include <algorithm>
#include <cmath>
#include <span>
#include <stdexcept>

namespace demo
{
// Project each light's finite influence onto the world axes. The shader
// intersects three bit sets and tests the exact range/cone before tracing.
// There is no camera input, list truncation per cell, or temporal selection.
struct ProbeLightGrid
{
    static constexpr unsigned capacity = DDGI_MASK_GROUPS * 128; // 256 points + 128 spots
    struct Light
    {
        glm::vec4 positionRange;
        glm::vec4 colorInnerCos; // negative for points
        glm::vec4 directionOuterCos;
    };
    glm::vec4 origin;
    glm::vec4 scale;
    glm::uvec4 masks[DDGI_MASK_GROUPS][3][DDGI_AXIS_BINS];
    Light lights[capacity];

    // Support along a unit axis of a spherical sector of unit radius.
    static float extent(float projection, float outerCos)
    {
        if (projection >= outerCos) return 1.f;
        return std::max(0.f, projection * outerCos +
            std::sqrt(std::max(0.f, (1.f - projection*projection) * (1.f - outerCos*outerCos))));
    }

    void build(std::span<const shaderio::FlaxDDGIRadianceSource> sources)
    {
        if (sources.size() > capacity)
            throw std::length_error("DDGI light grid smaller than renderer light buffers");
        for (auto& group : masks)
            for (auto& axis : group)
                std::fill_n(axis, DDGI_AXIS_BINS, glm::uvec4(0));
        glm::vec3 lo(0), hi(0);
        for (const auto& s : sources)
        {
            const glm::vec3 p(s.positionAndRange);
            lo = glm::min(lo, p - s.positionAndRange.w);
            hi = glm::max(hi, p + s.positionAndRange.w);
        }
        origin = glm::vec4(lo, 0);
        scale = glm::vec4(float(DDGI_AXIS_BINS) / glm::max(hi-lo, glm::vec3(.001f)), 0);
        for (unsigned i = 0; i < sources.size(); ++i)
        {
            const auto& s = sources[i];
            const bool spot = s.colorAndType.w == float(shaderio::LFlaxRadianceSourceSpot);
            lights[i] = {s.positionAndRange,
                glm::vec4(glm::vec3(s.colorAndType), spot ? s.shapeAxisXAndHalfWidth.w : -1.f),
                s.directionAndCone};
            for (unsigned axis = 0; axis < 3; ++axis)
            {
                const float center = (s.positionAndRange[axis] - lo[axis]) * scale[axis];
                const float radius = s.positionAndRange.w * scale[axis];
                const auto edge = [&](float sign) {
                    const float support = spot ? extent(sign*s.directionAndCone[axis], s.directionAndCone.w) : 1.f;
                    // Pad outwards for CPU/GPU rounding near bin and cone boundaries.
                    const float bin = center + sign * (radius * support + .01f);
                    return int(std::clamp(bin, 0.f, float(DDGI_AXIS_BINS - 1)));
                };
                auto& bins = masks[i / 128][axis];
                const int last = edge(1);
                for (int j = edge(-1); j <= last; ++j)
                    bins[j][(i / 32) % 4] |= 1u << (i % 32);
            }
        }
    }
};
static_assert(offsetof(ProbeLightGrid, lights) == DDGI_LIGHT_ROWS * 16);
static_assert(sizeof(ProbeLightGrid::Light) == 48);
}
