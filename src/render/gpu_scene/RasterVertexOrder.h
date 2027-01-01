#pragma once

#include "RasterVertex.h"
#include <meshoptimizer.h>
#include <algorithm>
#include <span>
#include <vector>

namespace demo::raster_vertex
{
    // Scratch storage for one static mesh. Upload consumes both spans before
    // the next mesh. The asset and its independent shadow geometry stay intact.
    struct FetchOrder
    {
        std::vector<uint8_t> vertices;
        std::vector<uint32_t> indices;
        std::vector<uint32_t> remap;

        bool build(std::span<const uint8_t> source, uint32_t count, std::span<const uint32_t> base,
                   std::span<const uint32_t> derived, uint32_t firstLodCount)
        {
            if (!count || source.size() != std::size_t(count) * sourceStride ||
                base.empty() || base.size() % 3 || derived.size() % 3 ||
                !firstLodCount || firstLodCount % 3 || firstLodCount > derived.size())
                return false;

            // Put vertices touched by LOD1 first, then the remaining LOD0 vertices.
            // Compare all 48 original bytes before quantization to preserve seams.
            indices.assign(derived.begin(), derived.begin() + firstLodCount);
            indices.insert(indices.end(), base.begin(), base.end());
            indices.insert(indices.end(), derived.begin() + firstLodCount, derived.end());
            if (*std::max_element(indices.begin(), indices.end()) >= count)
                return false;
            remap.resize(count);
            auto unique = meshopt_generateVertexRemap(remap.data(), indices.data(), indices.size(),
                                                     source.data(), count, sourceStride);
            // Keep unreferenced positions too, so local bounds cannot shrink.
            for (auto& id : remap)
                if (id == UINT32_MAX)
                    id = static_cast<uint32_t>(unique++);
            vertices.resize(unique * sourceStride);
            meshopt_remapVertexBuffer(vertices.data(), source.data(), count, sourceStride, remap.data());

            // Restore the exact draw order, including the depth-only suffix.
            meshopt_remapIndexBuffer(indices.data(), base.data(), base.size(), remap.data());
            meshopt_remapIndexBuffer(indices.data() + base.size(), derived.data(), derived.size(), remap.data());
            return true;
        }
    };
}
