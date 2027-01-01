#include "../../src/render/gpu_scene/RasterIndexRanges.h"
#include <array>
#include <numeric>
#include <vector>

int main()
{
    using namespace demo::raster_range;
    constexpr size_t stride = demo::raster_vertex::sourceStride;
    std::vector<uint8_t> vertices(397 * 3 * stride);
    std::vector<uint32_t> indices(vertices.size() / stride);
    std::iota(indices.begin(), indices.end(), 0u);
    glm::mat4 transform(1.f);
    transform[0] = glm::vec4(0.f, -2.f, .1f, 0.f);
    transform[1] = glm::vec4(3.f, .03f, 0.f, 0.f);
    transform[3] = glm::vec4(-18.f, 1.5f, 42.f, 1.f);
    const glm::vec3 center(transform[3]), extent(4, 3, 2);
    for (size_t i = 0; i < indices.size(); ++i)
    {
        const glm::vec3 p(float(i) / float(indices.size()) * 2.f - 1.f,
                          float(i % 9) * .25f - 1.f, float(i % 17) * .125f - 1.f);
        std::memcpy(vertices.data() + i * stride, &p, 12);
    }

    for (uint32_t n = 128; n <= indices.size() / 3; ++n)
    {
        const auto words = build(vertices, std::span(indices).first(n * 3), transform, center, extent);
        for (uint32_t part = 0; part < parts; ++part)
        {
            const auto bits = words[part];
            if (!bits) return 1;
            const glm::uvec3 shift(0, 5, 10);
            const auto lo = glm::vec3((glm::uvec3(bits) >> shift) & 31u);
            const auto hi = glm::vec3((glm::uvec3(bits >> 15) >> shift) & 31u);
            const auto mid = center + ((lo + hi) / 31.f - 1.f) * extent;
            const auto radius = (hi - lo) / 31.f * extent + extent * .0002f + .002f;
            const uint32_t begin = n * part / parts;
            const uint32_t end = n * (part + 1) / parts;
            for (uint32_t i = begin * 3; i < end * 3; ++i)
            {
                glm::vec3 p;
                std::memcpy(&p, vertices.data() + i * stride, 12);
                const glm::vec3 world(transform * glm::vec4(p, 1.f));
                if (glm::any(glm::greaterThan(glm::abs(world - mid), radius))) return 2;
            }
        }
    }
    if (build(vertices, std::span(indices).first(381), transform, center, extent) != glm::uvec4(0)) return 3;
    if (build(vertices, std::span(indices).first(385), transform, center, extent) != glm::uvec4(0)) return 4;
    indices.back() = UINT32_MAX;
    if (build(vertices, indices, transform, center, extent) != glm::uvec4(0)) return 5;
    if (packBox(center - extent, center + extent, center, extent) == 0) return 6;
    if (packBox(center - extent * 2.f, center, center, extent) != 0) return 7;
    return 0;
}
