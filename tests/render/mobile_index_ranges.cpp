#include "../../src/render/gpu_scene/RasterIndexRanges.h"
#include "../../src/render/gpu_scene/RasterSpatialBounds.h"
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

    // Static cutouts use three words for the source range only. Check the
    // split at every triangle remainder, including the last index.
    std::vector<uint32_t> leaves(4098 * 3);
    for (size_t i = 0; i < leaves.size(); ++i)
        leaves[i] = uint32_t(i % (indices.size() / 3)) + uint32_t(i / 4098) * (indices.size() / 3);
    if (buildCutout(vertices, std::span(leaves).first(4095 * 3), transform, center, extent) != glm::uvec3(0))
        return 14;
    for (uint32_t triangles = 4096; triangles <= 4098; ++triangles)
    {
        auto words = buildCutout(vertices, std::span(leaves).first(triangles * 3), transform, center, extent);
        if (words.x == words.z || glm::any(glm::equal(words, glm::uvec3(0)))) return 15;
        const glm::vec3 parent = glm::max(extent, glm::vec3(.001f)) * 1.0002f + .002f;
        for (uint32_t part = 0; part < 3; ++part)
        {
            const glm::uvec3 shift(0, 5, 10);
            const auto lo = glm::vec3((glm::uvec3(words[part]) >> shift) & 31u);
            const auto hi = glm::vec3((glm::uvec3(words[part] >> 15) >> shift) & 31u);
            const auto mid = center + ((lo + hi) / 31.f - 1.f) * parent;
            const auto half = (hi - lo) / 31.f * parent + .002f;
            for (uint32_t i = triangles * part / 3 * 3; i < triangles * (part + 1) / 3 * 3; ++i)
            {
                glm::vec3 p;
                std::memcpy(&p, vertices.data() + size_t(leaves[i]) * stride, 12);
                const glm::vec3 world(transform * glm::vec4(p, 1.f));
                if (glm::any(glm::greaterThan(glm::abs(world - mid), half))) return 16;
            }
        }
    }
    if (buildCutout(vertices, leaves, transform, center, extent * .01f) != glm::uvec3(0)) return 17;
    leaves.back() = UINT32_MAX;
    if (buildCutout(vertices, leaves, transform, center, extent) != glm::uvec3(0)) return 18;

    // A vertex at the extremum of a plane may belong to any child. Reproduce
    // the shader's packed support function for all signs and axis-aligned normals.
    const auto spatial = demo::raster_spatial::build(vertices, transform, center, extent);
    if (glm::any(glm::equal(spatial, glm::uvec4(0)))) return 8;
    for (int x = -2; x <= 2; ++x)
    for (int y = -2; y <= 2; ++y)
    for (int z = -2; z <= 2; ++z)
    {
        if (!x && !y && !z) continue;
        const glm::vec3 normal = glm::normalize(glm::vec3(x, y, z));
        const glm::vec3 scaled = normal * extent;
        float support = -std::numeric_limits<float>::infinity();
        for (int child = 0; child < 4; ++child)
        {
            float sum = 0.f;
            for (int axis = 0; axis < 3; ++axis)
            {
                const int shift = axis * 5 + (scaled[axis] > 0.f ? 15 : 0);
                sum += float((spatial[child] >> shift) & 31u) * scaled[axis];
            }
            support = std::max(support, sum * (2.f / 31.f) - (scaled.x + scaled.y + scaled.z));
        }
        for (size_t i = 0; i < indices.size(); ++i)
        {
            glm::vec3 p;
            std::memcpy(&p, vertices.data() + i * stride, 12);
            const auto world = glm::vec3(transform * glm::vec4(p, 1.f));
            if (glm::dot(world - center, normal) > support + .00001f) return 9;
        }
    }
    using demo::raster_spatial::build;
    if (build(std::span(vertices).first(3 * stride), transform, center, extent) != glm::uvec4(0)) return 10;
    if (build(std::span(vertices).first(5 * stride - 1), transform, center, extent) != glm::uvec4(0)) return 11;
    if (build(vertices, transform, center, extent * .01f) != glm::uvec4(0)) return 12;
    const float invalid = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(vertices.data(), &invalid, 4);
    if (build(vertices, transform, center, extent) != glm::uvec4(0)) return 13;
    return 0;
}
