#pragma once
#include "../scene/SceneAsset.h"
#include "../scene/geometry/MeshLodBuilder.h"
#include "../scene/geometry/MeshletConverter.h"
#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace demo::host {

// A group is an atomic refinement unit. Every coarse cluster in the group
// refers to the same range of finer clusters. Visiting a shared range once
// prevents duplicate triangles when adjacent parents both need refinement.
class FrontierClusters {
    struct Cluster {
        uint32_t first, count, childBegin, childEnd;
        float error;
    };
    std::vector<Cluster> nodes;
    std::vector<uint32_t> indices;

    void emit(uint32_t begin,uint32_t end,float tolerance,std::vector<uint32_t>& out) const {
        uint32_t last=UINT32_MAX;
        for(auto i=begin;i<end;++i){
            const auto& n=nodes[i];
            if(n.childBegin!=n.childEnd && n.error>tolerance){
                if(last!=n.childBegin)emit(n.childBegin,n.childEnd,tolerance,out);
                last=n.childBegin;
            } else {
                out.insert(out.end(),indices.begin()+n.first,indices.begin()+n.first+n.count);
            }
        }
    }

public:
    uint64_t sharedEdges{};
    size_t count() const {return nodes.size();}

    // Build 3 progressively coarser cuts. Keep all border vertices locked
    // while simplifying a group so neighbouring groups may refine separately.
    std::vector<uint32_t> cut(const SceneAsset::MeshletPayload& input,const float* vertices,
                              uint32_t vertexCount,float tolerance){
        nodes.clear();
        sharedEdges=0;
        if(input.meshletData.empty() || input.indexData.empty())return {};
        if(input.meshletData.size()%sizeof(SceneMeshlet) || input.indexData.size()%4)
            throw std::invalid_argument("Misaligned cluster source");
        indices.resize(input.indexData.size()/4);
        std::memcpy(indices.data(),input.indexData.data(),input.indexData.size());
        for(auto v:indices)if(v>=vertexCount)throw std::out_of_range("Invalid cluster vertex");
        for(size_t off=0;off<input.meshletData.size();off+=sizeof(SceneMeshlet)){
            SceneMeshlet src;
            std::memcpy(&src,input.meshletData.data()+off,sizeof(src));
            if(src.indexCount%3 || uint64_t(src.indexOffset)+src.indexCount>indices.size())
                throw std::out_of_range("Invalid cluster range");
            nodes.push_back({src.indexOffset,src.indexCount,0,0,0});
        }
        // Remap only the vertices touched by each group. Repacking all
        // attributes for every group is quadratic on large source meshes.
        std::vector<uint32_t> remap(vertexCount,UINT32_MAX);
        uint32_t begin=0,end=uint32_t(nodes.size());
        for(unsigned level=0;level<3 && end>begin+1;++level){
            uint32_t group=begin;
            while(group<end){
                uint32_t stop=std::min(end,group+8u);
                // Never split a shared refinement range between groups.
                while(stop<end && nodes[stop].childEnd && nodes[stop].childBegin==nodes[stop-1].childBegin)++stop;
                std::vector<uint32_t> source;
                float error=0;
                for(uint32_t i=group;i<stop;++i){
                    const auto& n=nodes[i];
                    source.insert(source.end(),indices.begin()+n.first,indices.begin()+n.first+n.count);
                    error=std::max(error,n.error);
                }
                std::vector<uint32_t> local,global;
                std::vector<float> records;
                local.reserve(source.size());
                for(auto v:source){
                    if(remap[v]==UINT32_MAX){
                        remap[v]=uint32_t(global.size());
                        global.push_back(v);
                        auto first=vertices+size_t(v)*12;
                        records.insert(records.end(),first,first+12);
                    }
                    local.push_back(remap[v]);
                }
                auto result=MeshLodBuilder::build(records.data(),uint32_t(global.size()),48,{true,true},
                                                  local.data(),local.size(),1);
                for(auto v:global)remap[v]=UINT32_MAX;
                if(!result.levels.empty()){
                    error+=result.levels[0].geometricError;
                    source=std::move(result.indices);
                    for(auto& index:source)index=global[index];
                }
                constexpr uint32_t capacity=124*3;
                for(size_t first=0;first<source.size();first+=capacity){
                    uint32_t length=uint32_t(std::min<size_t>(capacity,source.size()-first));
                    if(first)sharedEdges+=stop-group;
                    nodes.push_back({uint32_t(indices.size()),length,group,stop,error});
                    indices.insert(indices.end(),source.begin()+first,source.begin()+first+length);
                }
                group=stop;
            }
            begin=end;
            end=uint32_t(nodes.size());
        }
        std::vector<uint32_t> out;
        emit(begin,end,tolerance,out);
        return out;
    }
};
}
