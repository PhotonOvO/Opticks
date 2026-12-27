#include <cstddef>
#include <cstdint>
#include "../../src/render/features/RadianceCache/ProbeLightGrid.h"
#include <array>
#include <cstdio>
#include <random>

using demo::ProbeLightGrid;
using Source = shaderio::FlaxDDGIRadianceSource;

// Mirror the shader's three mask loads, including the 32/128 light boundaries.
static bool candidate(const ProbeLightGrid& grid, glm::vec3 point, unsigned index)
{
    const glm::vec3 cell = (point - glm::vec3(grid.origin)) * glm::vec3(grid.scale);
    for (int axis = 0; axis < 3; ++axis)
    {
        if (cell[axis] < 0 || cell[axis] >= DDGI_AXIS_BINS) return false;
        const auto mask = grid.masks[index / 128][axis][int(cell[axis])];
        if (!(mask[(index / 32) % 4] & (1u << (index % 32)))) return false;
    }
    return true;
}

int main()
{
    std::mt19937 rng(720);
    std::uniform_real_distribution<float> rand(-1.f, 1.f);
    auto direction = [&] { return glm::normalize(glm::vec3(rand(rng), rand(rng), rand(rng))); };
    std::array<Source, ProbeLightGrid::capacity> sources{};
    for (unsigned i = 0; i < sources.size(); ++i)
    {
        auto& s = sources[i];
        s.positionAndRange = glm::vec4(direction() * 25.f, 10.01f + 10.f*rand(rng));
        s.colorAndType = glm::vec4(1, 1, 1, i % 2);
        const float angle = .785f * (1.f + rand(rng));
        s.directionAndCone = glm::vec4(direction(), std::cos(angle));
        s.shapeAxisXAndHalfWidth.w = std::cos(angle * .75f);
    }
    ProbeLightGrid grid;
    for (unsigned n : {384u, 0u, 1u, 16u, 32u, 127u, 128u, 129u, 146u})
    {
        grid.build(std::span(sources).first(n));
        for (unsigned i = 0; i < sources.size(); ++i)
        {
            const auto& s = sources[i];
            const glm::vec3 p(s.positionAndRange);
            if (candidate(grid,p,i) != (i < n)) return 1;
            if (i >= n) continue;
            if (grid.lights[i].positionRange != s.positionAndRange) return 2;
            const glm::vec3 axis(s.directionAndCone);
            for (int k = 0; k < 1024; ++k)
            {
                glm::vec3 v = direction();
                if (i % 2)
                {
                    const float c = k % 2 ? s.directionAndCone.w : 1.f;
                    const glm::vec3 tangent = glm::normalize(glm::cross(axis, v));
                    v = c * axis + std::sqrt(1.f - c*c) * tangent;
                }
                const float radius = s.positionAndRange.w * (k % 3 ? .99999f : .5f*(1.f + rand(rng)));
                if (!candidate(grid, p + radius*v, i))
                {
                    std::fprintf(stderr, "Missing source %u of %u, sample %d\n", i,n,k);
                    return 3;
                }
            }
        }
    }
    // Dense overlap must retain every source and clearing a frame must remove all.
    for (auto& s : sources) s.positionAndRange = glm::vec4(1, 2, 3, 4);
    grid.build(sources);
    for (unsigned i = 0; i < sources.size(); ++i)
        if (!candidate(grid, {1,2,3},i) || candidate(grid, {32,2,3},i)) return 4;
    grid.build({});
    for (const auto& group : grid.masks)
        for (const auto& axis : group)
            for (auto word : axis)
                if (word != glm::uvec4(0)) return 5;
}
