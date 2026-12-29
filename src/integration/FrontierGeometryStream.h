#pragma once
#include "FrontierCut.h"
#include "../render/gpu_scene/FrontierPagePool.h"
#include <cstring>

namespace demo::host {

// Bridge between the immutable archive, GPU selection, and the shared page
// pool. A scene change invalidates this entire stream, including late jobs.
class FrontierGeometryStream {
    using Pool=FrontierPagePool;
    Pool& pool;
    std::shared_ptr<const FrontierGeometry> archive;
    uint64_t scene;
    std::vector<uint32_t> homes;
    using Areas=std::shared_ptr<const std::vector<glm::vec3>>;
    std::shared_ptr<std::vector<Areas>> areas;
public:
    FrontierGeometryStream(Pool& target,std::shared_ptr<const FrontierGeometry> source)
        :pool(target),archive(std::move(source)),scene(target.scene()),
         areas(std::make_shared<std::vector<Areas>>(archive->pages().size())) {
        if(target.detailStride())return;
        uint64_t offset=0;
        for(const auto& p:archive->pages()) {
            homes.push_back(uint32_t(offset));
            offset+=Pool::aligned(size(p));
            if(offset>target.capacity()) {
                homes.clear();
                break;
            }
        }
    }

    // Read on the render thread only after pool publication. Keep triangle
    // areas for emitter importance sampling, never a second full vertex arena.
    Areas triangleAreas(uint32_t page) const {return std::atomic_load(&areas->at(page));}

    static Areas measure(const FrontierGeometry::Payload& payload) {
        auto vectors=std::make_shared<std::vector<glm::vec3>>();
        vectors->reserve(payload.indices.size()/3);
        auto position=[&](size_t j) {
            auto& v=payload.vertices.at(payload.indices[j]);
            return glm::vec3(v[0],v[1],v[2]);
        };
        for(size_t j=0;j<payload.indices.size();j+=3) {
            auto a=position(j);
            vectors->push_back(.5f*glm::cross(position(j+1)-a,position(j+2)-a));
        }
        return vectors;
    }
    void updateAreas(uint32_t id, const FrontierGeometry::Payload& payload) {
        std::atomic_store(&areas->at(id),measure(payload));
    }

    Pool::Key key(uint32_t id) const {
        if(id>=archive->pages().size())throw std::out_of_range("Invalid geometry feedback");
        return {{Pool::Kind::geometry,archive->pages()[id].id},scene,1};
    }
    static uint32_t size(const FrontierGeometry::Page& p) {
        return 48*p.vertices+4*p.indices;
    }
    bool request(uint32_t id,uint32_t priority,bool pin=false) {
        auto k=key(id);
        return pool.request(k,priority,size(archive->pages()[id]),
            [file=archive,id,areas=areas](const std::atomic_bool& cancelled) {
                if(cancelled)return Pool::Data{};
                auto payload=file->read(id);
                std::atomic_store(&areas->at(id),measure(payload));
                const auto v=payload.vertices.size()*48,i=payload.indices.size()*4;
                Pool::Data data(v+i);
                std::memcpy(data.data(),payload.vertices.data(),v);
                std::memcpy(data.data()+v,payload.indices.data(),i);
                return data;
            },pin || archive->residentRoot(id),homes.empty()?UINT32_MAX:homes[id]);
    }
    void pin() {
        for(auto& m:archive->meshes())for(auto i=m.root;i<m.end;++i)request(i,UINT32_MAX);
    }
    bool fill(std::span<FrontierCut::State> state) const {
        if(state.size()!=archive->pages().size())throw std::invalid_argument("Invalid page state array");
        bool valid=scene==pool.scene();
        for(uint32_t i=0;i<state.size();++i) {
            auto k=key(i);
            auto m=pool.find(k.name);
            state[i].resident=m && m->key==k;
            if(archive->residentRoot(i) && !state[i].resident)valid=false;
        }
        return valid;
    }
    uint32_t accept(const FrontierTraversal::Feedback& feedback,
                    std::span<const uint32_t> priorities={}) {
        const auto& requests=feedback.overflow?feedback.requests:feedback.queue;
        if(!priorities.empty() && priorities.size()!=archive->pages().size())
            throw std::invalid_argument("Invalid geometry priority array");
        uint32_t n=0;
        for(auto i:requests) {
            if(i>=archive->pages().size())throw std::out_of_range("Invalid page request");
            n+=request(i,priorities.empty()?archive->pages()[i].level+1:priorities[i]);
        }
        return n;
    }
};
} // namespace demo::host
