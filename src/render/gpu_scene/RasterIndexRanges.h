#pragma once

#include "RasterVertex.h"
#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>

namespace demo::raster_range
{
    // Match the triangle-aligned boundaries used by gpuCullingMain.
    inline constexpr uint32_t parts = 4;
    inline constexpr uint32_t minIndices = 384;

    // Each half-axis is represented in the parent box's coordinate system.
    // Round outwards. Zero means no test, including any invalid bound.
    inline uint32_t packBox(glm::vec3 lo, glm::vec3 hi, glm::vec3 center, glm::vec3 extent)
    {
        uint32_t packed = 0x80000000u;
        for (int axis = 0; axis < 3; ++axis)
        {
            const float size = std::max(extent[axis], .001f);
            const float a = (lo[axis] - center[axis]) / size;
            const float b = (hi[axis] - center[axis]) / size;
            if (!(a >= -1.f && a <= b && b <= 1.f)) return 0;
            packed |= uint32_t(std::floor((a + 1.f) * 15.5f)) << (5 * axis);
            packed |= uint32_t(std::ceil((b + 1.f) * 15.5f)) << (15 + 5 * axis);
        }
        return packed;
    }

    // CPU-side asset positions and indices still use their original order.
    // Fetch remapping changes vertex IDs but keeps triangle order intact.
    inline glm::uvec4 build(std::span<const uint8_t> vertices, std::span<const uint32_t> indices,
                            const glm::mat4& transform, glm::vec3 center, glm::vec3 extent)
    {
        constexpr uint32_t stride = raster_vertex::sourceStride;
        if (indices.size() < minIndices || indices.size() % 3 || vertices.size() % stride ||
            indices.size() > std::numeric_limits<uint32_t>::max() / 2)
            return {};
        glm::uvec4 bounds(0u);
        const uint32_t triangles = static_cast<uint32_t>(indices.size() / 3);
        for (uint32_t part = 0; part < parts; ++part)
        {
            const size_t begin = (uint64_t(triangles) * part / parts) * 3;
            const size_t end = (uint64_t(triangles) * (part + 1) / parts) * 3;
            glm::vec3 lo(std::numeric_limits<float>::max()), hi(-lo);
            for (size_t i = begin; i < end; ++i)
            {
                if (indices[i] >= vertices.size() / stride) return {};
                glm::vec3 p;
                std::memcpy(&p, vertices.data() + size_t(indices[i]) * stride, 3 * sizeof(float));
                p = glm::vec3(transform * glm::vec4(p, 1.f));
                if (glm::any(glm::isnan(p)) || glm::any(glm::isinf(p))) return {};
                lo = glm::min(lo, p);
                hi = glm::max(hi, p);
            }
            bounds[part] = packBox(lo, hi, center, extent);
        }
        return bounds;
    }
}
