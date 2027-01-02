#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace demo::raster_vertex
{
    // Lives for one scene build. All views point into the immutable asset.
    // Count and material narrow the search. Only byte-identical meshes share a tag.
    class OpaqueGroups
    {
        struct Source
        {
            uint32_t tag;
            uint32_t firstLodCount;
            std::span<const uint8_t> vertices;
            std::span<const std::byte> indices;
            std::span<const uint32_t> levels;
        };
        std::unordered_multimap<uint64_t, Source> m_sources;

    public:
        uint32_t find(uint32_t material, std::span<const uint8_t> vertices,
                      std::span<const std::byte> indices, std::span<const uint32_t> levels,
                      uint32_t firstLodCount = 0)
        {
            if (vertices.empty() || indices.empty() || material == UINT32_MAX) return 0;
            const uint64_t key = (uint64_t(material) << 32) | uint32_t(indices.size());
            const auto [first, last] = m_sources.equal_range(key);
            for (auto it = first; it != last; ++it)
            {
                const auto& source = it->second;
                if (firstLodCount == source.firstLodCount &&
                    std::ranges::equal(vertices, source.vertices) &&
                    std::ranges::equal(indices, source.indices) &&
                    std::ranges::equal(levels, source.levels))
                    return source.tag;
            }
            const auto tag = uint32_t(m_sources.size() + 1);
            m_sources.emplace(key, Source{tag, firstLodCount, vertices, indices, levels});
            return tag;
        }
    };

    // Mesh IDs need not follow upload order. Only earlier records can own a range.
    class OpaqueUploads
    {
        OpaqueGroups m_groups;
        std::vector<uint32_t> m_owners;

    public:
        uint32_t owner(uint32_t mesh, uint32_t material, std::span<const uint8_t> vertices,
                       std::span<const std::byte> indices, std::span<const uint32_t> derived,
                       uint32_t firstLodCount)
        {
            // The first LOD boundary changes FetchOrder even for equal index bytes.
            // Include the entire derived block, including any depth-only suffix.
            const auto tag = m_groups.find(material, vertices, indices, derived, firstLodCount);
            if (!tag) return mesh;
            if (tag > m_owners.size()) m_owners.push_back(mesh);
            return m_owners[tag - 1];
        }
    };
}
