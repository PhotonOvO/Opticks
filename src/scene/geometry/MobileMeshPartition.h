#pragma once

#include "../../loader/GltfLoader.h"
#include <algorithm>
#include <numeric>
#include <span>
#include <stdexcept>
#include <utility>

namespace demo {

// Split only large, static opaque primitives. Material and source identities
// are retained, and no triangle crosses a split or gets clipped at the plane.
inline void partitionMobileMeshes(GltfModel& model, int actorMesh, size_t limit = 4096)
{
    if (!limit) throw std::invalid_argument("Zero mesh partition size");
    std::vector<GltfMeshData> parts;
    std::vector<uint32_t> offsets(model.meshes.size()+1);
    for (size_t i=0; i<model.meshes.size(); ++i)
    {
        auto& src = model.meshes[i];
        offsets[i] = uint32_t(parts.size());
        const size_t triangles = src.indices.size()/3;
        const size_t count = src.positions.size()/3;
        const bool opaque = src.materialIndex >= 0 && size_t(src.materialIndex) < model.materials.size()
            && model.materials[src.materialIndex].alphaMode == 0;
        if (triangles <= limit || !opaque || (actorMesh >= 0 && src.documentMeshIndex == actorMesh)
            || !src.variantBindings.empty() || src.indices.size()%3 || !count)
        {
            parts.push_back(std::move(src));
            continue;
        }
        if ((!src.normals.empty() && src.normals.size()!=3*count) ||
            (!src.texCoords.empty() && src.texCoords.size()!=2*count) ||
            (!src.tangents.empty() && src.tangents.size()!=4*count) ||
            *std::max_element(src.indices.begin(),src.indices.end()) >= count)
            throw std::invalid_argument("Invalid partition source geometry");

        // Move the vertex arrays out before copying the small metadata record.
        GltfMeshData data;
        data.positions.swap(src.positions);
        data.normals.swap(src.normals);
        data.texCoords.swap(src.texCoords);
        data.tangents.swap(src.tangents);
        data.indices.swap(src.indices);
        std::vector<glm::vec3> centers(triangles);
        std::vector<uint32_t> order(triangles);
        std::iota(order.begin(), order.end(), 0u);
        for (size_t t=0; t<triangles; ++t)
        {
            glm::vec3 sum(0.f);
            for (size_t j=0; j<3; ++j)
            {
                const float* p = data.positions.data()+3*size_t(data.indices[3*t+j]);
                sum += glm::vec3(p[0],p[1],p[2]);
            }
            centers[t] = glm::mat3(src.transform)*sum;
        }

        std::vector<uint32_t> remap(count, UINT32_MAX);
        const auto split = [&](auto& self, std::span<uint32_t> ids) -> void {
            if (ids.size()>limit)
            {
                auto lo = centers[ids.front()], hi = lo;
                for (auto id : ids) {
                    lo = glm::min(lo,centers[id]);
                    hi = glm::max(hi,centers[id]);
                }
                const auto extent = hi-lo;
                int axis = extent.x > extent.y ? 0 : 1;
                if (extent.z > extent[axis]) axis = 2;
                const auto half = ids.size()/2;
                std::nth_element(ids.begin(),ids.begin()+half,ids.end(),[&](auto a, auto b) {
                    const auto x = centers[a][axis], y = centers[b][axis];
                    return x==y ? a<b : x<y;
                });
                self(self,ids.first(half));
                self(self,ids.subspan(half));
                return;
            }
            auto& out = parts.emplace_back(src);
            out.indices.reserve(ids.size()*3);
            for (auto id : ids)
                for (size_t j=0; j<3; ++j)
                {
                    const uint32_t v = data.indices[3*size_t(id)+j];
                    if (remap[v] == UINT32_MAX)
                    {
                        remap[v] = uint32_t(out.positions.size()/3);
                        const auto append = [v](auto& dst, const auto& from, size_t stride) {
                            if (!from.empty())
                                dst.insert(dst.end(), from.begin()+v*stride, from.begin()+(v+1)*stride);
                        };
                        append(out.positions,data.positions,3);
                        append(out.normals,data.normals,3);
                        append(out.texCoords,data.texCoords,2);
                        append(out.tangents,data.tangents,4);
                    }
                    out.indices.push_back(remap[v]);
                }
            for (auto id : ids)
                for (size_t j=0; j<3; ++j)
                    remap[data.indices[3*size_t(id)+j]] = UINT32_MAX;
        };
        split(split, order);
    }
    offsets.back() = uint32_t(parts.size());
    for (auto& node : model.nodes)
    {
        const size_t start = node.firstMeshIndex;
        const size_t end = start + node.meshCount;
        if (end >= offsets.size()) throw std::out_of_range("Invalid source node range");
        node.firstMeshIndex = offsets[start];
        node.meshCount = offsets[end] - offsets[start];
    }
    model.meshes.swap(parts);
}
}
