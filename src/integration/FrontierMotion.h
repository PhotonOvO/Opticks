#pragma once
#include "FrontierGeometryStream.h"
#include "../scene/RuntimeSceneUpdate.h"
#include <map>

namespace demo::host {

// Dynamic meshes retain an exact topology. Other meshes in the same
// scene continue to traverse the LOD hierarchy and stream independently.
class FrontierMotion {
    using Geometry=FrontierGeometry;
    using Pool=FrontierPagePool;
    struct Part {
        uint32_t id{};
        Geometry::Payload payload;
        std::vector<Geometry::Vertex> rest;
        Geometry::Page bounds,previous;
    };
    struct Mesh {
        std::vector<Part> parts;
        std::vector<float> uv;
        std::vector<uint32_t> indices;
        bool changed{};
    };
    rhi::Device& device;
    Pool& pool;
    FrontierGeometryStream& geometry;
    const Geometry& archive;
    std::map<uint32_t,Mesh> meshes;
    std::vector<const Part*> parts;
    std::unique_ptr<rhi::CommandAllocator> allocator;
    std::unique_ptr<rhi::CommandBuffer> cmd;
    Pool::Owner owner{};
    rhi::BufferHandle staging{};
    uint64_t capacity{};
    Mesh& promote(uint32_t index);
public:
    bool pending{},promoted{};
    uint64_t uploads{},bytes{},updates{},promotions{},settles{};
    FrontierMotion(rhi::Device&,Pool&,FrontierGeometryStream&,const Geometry&);
    ~FrontierMotion();
    std::vector<uint32_t> resolve(std::span<const RuntimeDeformation>) const;
    void edit(std::span<const RuntimeDeformation>,std::span<const uint32_t> meshes);
    void finish();
    void select(std::vector<uint32_t>&) const;
    bool dynamic(uint32_t mesh) const {return meshes.contains(mesh);}
    bool changed(uint32_t mesh) const {
        auto it=meshes.find(mesh);
        return it!=meshes.end() && it->second.changed;
    }
    const Geometry::Page& bounds(uint32_t id,bool previous=false) const {
        auto* p=parts.at(id);
        return p?(previous?p->previous:p->bounds):archive.pages()[id];
    }
    rhi::SubmissionToken producer() const {return owner.token;}
    uint64_t stagingBytes() const {return capacity;}
};
} // namespace demo::host
