#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <vector>
#include <glm/glm.hpp>

namespace demo::host::geometry {

// Cancel opposite half edges, retaining orientation, multiplicity, seams and
// source vertex identity. A legal independent replacement has the exact same
// boundary chain, including around holes and non-manifold junctions.
inline std::vector<int64_t> boundary(std::span<const uint32_t> indices) {
    std::vector<int64_t> edges;
    edges.reserve(indices.size());
    for(size_t i=0;i<indices.size();i+=3)for(unsigned j=0;j<3;++j) {
        const auto a=indices[i+j],b=indices[i+(j+1)%3];
        if(a==b)continue;
        edges.push_back((int64_t(std::min(a,b))<<32)|std::max(a,b));
        // Geometry offsets are bounded by UINT32_MAX bytes (48 B/vertex).
        if(a>b)edges.back()=-edges.back();
    }
    std::sort(edges.begin(),edges.end(),[](auto a,auto b){return std::abs(a)<std::abs(b);});
    size_t n=0;
    for(size_t i=0;i<edges.size();) {
        auto key=std::abs(edges[i]);
        int64_t count=0;
        do {count+=edges[i++]>0?1:-1;}while(i<edges.size() && std::abs(edges[i])==key);
        while(count>0){edges[n++]=key;--count;}
        while(count<0){edges[n++]=-key;++count;}
    }
    edges.resize(n);
    return edges;
}

// Bidirectional geometric envelope of two cuts of the same atomic group.
// Positions are indexed by source vertex ID. No assumption of planar
// simplification or of an invertible collapse record is needed.
float envelope(std::span<const uint32_t> fine,std::span<const uint32_t> coarse,
               std::span<const glm::vec3> positions,float inherited);
} // namespace demo::host::geometry
