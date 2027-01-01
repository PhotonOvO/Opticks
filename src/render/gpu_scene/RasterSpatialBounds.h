#pragma once

#include "RasterIndexRanges.h"
#include <vector>

namespace demo::raster_spatial
{
    inline constexpr uint32_t minIndices = 3072;

    // Partition a temporary list of points, never the rendered vertices or indices.
    inline size_t split(std::span<glm::vec3> points)
    {
        auto lo = points.front(), hi = lo;
        for (auto p : points)
        {
            lo = glm::min(lo, p);
            hi = glm::max(hi, p);
        }
        const auto size = hi - lo;
        int axis = size.x > size.y ? 0 : 1;
        if (size.z > size[axis]) axis = 2;
        const size_t mid = points.size() / 2;
        std::nth_element(points.begin(), points.begin() + mid, points.end(),
                         [axis](auto a, auto b) { return a[axis] < b[axis]; });
        return mid;
    }

    inline glm::uvec4 build(std::span<const uint8_t> vertices, const glm::mat4& transform,
                            glm::vec3 center, glm::vec3 extent)
    {
        constexpr auto stride = raster_vertex::sourceStride;
        if (vertices.size() % stride || vertices.size() / stride < 4) return {};
        std::vector<glm::vec3> storage(vertices.size() / stride);
        for (size_t i = 0; i < storage.size(); ++i)
        {
            glm::vec3 p;
            std::memcpy(&p, vertices.data() + i * stride, 3 * sizeof(float));
            storage[i] = glm::vec3(transform * glm::vec4(p, 1.f));
            if (!std::isfinite(storage[i].x) || !std::isfinite(storage[i].y) ||
                !std::isfinite(storage[i].z)) return {};
        }
        std::span points(storage);
        const auto mid = split(points);
        glm::uvec4 bounds(0u);
        int index = 0;
        for (auto half : {points.first(mid), points.subspan(mid)})
        {
            const auto cut = split(half);
            for (auto group : {half.first(cut), half.subspan(cut)})
            {
                auto lo = group.front(), hi = lo;
                for (auto p : group)
                {
                    lo = glm::min(lo, p);
                    hi = glm::max(hi, p);
                }
                const auto word = raster_range::packBox(lo, hi, center, extent);
                if (!word) return {};
                bounds[index++] = word;
            }
        }
        return bounds;
    }
}
