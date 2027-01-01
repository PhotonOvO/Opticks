#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>

namespace demo::raster_vertex
{
    // Lives for one scene build. All views point into the immutable asset.
    // Count and material narrow the search. Only byte-identical meshes share a tag.
    class OpaqueGroups
    {
        struct Source
        {
            uint32_t tag;
            std::span<const uint8_t> vertices;
            std::span<const std::byte> indices;
            std::span<const uint32_t> levels;
        };
        std::unordered_multimap<uint64_t, Source> m_sources;

    public:
        uint32_t find(uint32_t material, std::span<const uint8_t> vertices,
                      std::span<const std::byte> indices, std::span<const uint32_t> levels)
        {
            if (vertices.empty() || indices.empty() || material == UINT32_MAX) return 0;
            const uint64_t key = (uint64_t(material) << 32) | uint32_t(indices.size());
            const auto [first, last] = m_sources.equal_range(key);
            for (auto it = first; it != last; ++it)
            {
                const auto& source = it->second;
                if (std::ranges::equal(vertices, source.vertices) &&
                    std::ranges::equal(indices, source.indices) &&
                    std::ranges::equal(levels, source.levels))
                    return source.tag;
            }
            const auto tag = uint32_t(m_sources.size() + 1);
            m_sources.emplace(key, Source{tag, vertices, indices, levels});
            return tag;
        }
    };
}
