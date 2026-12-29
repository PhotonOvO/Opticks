#include "FrontierMotion.h"
#include "../loader/GltfLoader.h"
#include <bit>
#include "../rhi/RHICommandBuffer.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

namespace demo::host {
using namespace rhi;
namespace {
// Match materialTangent in material_surface.h. The mantissa carries
// two signed octahedral components and one handedness bit. All of
// these values are finite floats, including during vertex fetch.
float packTangent(const float* t) {
    float length=std::abs(t[0])+std::abs(t[1])+std::abs(t[2]);
    if(!t[3] || !std::isfinite(length) || length<1e-12f)return -4.f;
    glm::vec2 xy=glm::vec2(t[0],t[1])/length;
    if(t[2]<0)xy={std::copysign(1-std::abs(xy.y),xy.x),std::copysign(1-std::abs(xy.x),xy.y)};
    auto pack=[](float v){return uint32_t(std::lround(std::clamp(v,-1.f,1.f)*1023)+1023);};
    return std::bit_cast<float>(0xc1000000u | pack(xy.x) | (pack(xy.y)<<11u) | (t[3]<0?0x400000u:0));
}
}
FrontierMotion::FrontierMotion(Device& d,Pool& p,FrontierGeometryStream& g,const Geometry& a)
    :device(d),pool(p),geometry(g),archive(a),parts(a.pages().size()) {}

FrontierMotion::~FrontierMotion() {
    owner.wait();
    cmd.reset();
    if(staging.isValid())device.destroyBuffer(staging);
}

FrontierMotion::Mesh& FrontierMotion::promote(uint32_t index) {
    auto [it,added]=meshes.try_emplace(index);
    auto& mesh=it->second;
    if(!added)return mesh;
    auto& m=archive.meshes()[index];
    mesh.uv.resize(2ull*m.vertices);
    mesh.indices.resize(m.indices);
    // On the first evaluated pose only, pull the exact vertices for this
    // mesh. The stable source IDs scatter into all duplicated cluster seams.
    for(auto id=m.begin;id<m.end && archive.pages()[id].leaf();++id) {
        geometry.request(id,UINT32_MAX,true);
        auto& part=mesh.parts.emplace_back();
        part.id=id;
        part.payload=archive.read(id);
        const auto& data=part.payload;
        part.rest=data.vertices;
        for(size_t j=0;j<data.source.size();++j)
            std::copy_n(data.vertices[j].data()+6,2,mesh.uv.data()+2ull*data.source[j]);
        for(size_t j=0;j<data.indices.size();++j)
            mesh.indices[3ull*data.triangles[j/3]+j%3]=data.source[data.indices[j]];
        part.previous=part.bounds=archive.pages()[id];
    }
    auto start=std::chrono::steady_clock::now();
    for(auto& part:mesh.parts) {
        auto key=geometry.key(part.id);
        while(pool.status(key)!=Pool::Stage::published) {
            pool.pump();
            if(pool.status(key)==Pool::Stage::failed ||
               std::chrono::steady_clock::now()-start>std::chrono::seconds(30))
                throw std::runtime_error("Cannot pin deformable geometry");
            std::this_thread::yield();
        }
        parts.at(part.id)=&part;
    }
    ++promotions;
    promoted=true;
    return mesh;
}

void FrontierMotion::select(std::vector<uint32_t>& cut) const {
    if(meshes.empty())return;
    std::erase_if(cut,[&](auto id){return dynamic(archive.pages()[id].mesh);});
    for(auto& [index,mesh]:meshes)for(auto& part:mesh.parts)cut.push_back(part.id);
    std::sort(cut.begin(),cut.end());
}

std::vector<uint32_t> FrontierMotion::resolve(std::span<const RuntimeDeformation> poses) const {
    std::vector<uint32_t> ids;
    ids.reserve(poses.size());
    for(auto& pose:poses) {
        uint32_t index=UINT32_MAX;
        for(uint32_t i=0;i<archive.meshes().size();++i) {
            if(pose.mesh!=UINT32_MAX && pose.mesh!=i)continue;
            auto& m=archive.meshes()[i];
            for(auto& obj:archive.instances().subspan(m.firstInstance,m.instanceCount))if(obj.node==pose.node) {
                if(index!=UINT32_MAX || m.instanceCount!=1)
                    throw std::invalid_argument("A local pose requires one independently deformable primitive");
                index=i;
            }
        }
        if(index==UINT32_MAX || pose.positions.size()!=archive.meshes()[index].vertices*3ull ||
           pose.normals.size()!=pose.positions.size() ||
           (!pose.previous.empty() && pose.previous.size()!=pose.positions.size()))
            throw std::invalid_argument("Deformation must address the original source vertices");
        ids.push_back(index);
    }
    return ids;
}

void FrontierMotion::edit(std::span<const RuntimeDeformation> poses,std::span<const uint32_t> ids) {
    pending=true;
    if(poses.empty())return;
    owner.wait();
    struct Transfer {const Part* part; uint32_t dst;};
    std::vector<Transfer> jobs;
    uint64_t total=0;
    for(size_t i=0;i<poses.size();++i) {
        auto& pose=poses[i];
        auto index=ids[i];
        auto& mesh=promote(index);
        mesh.changed=!pose.settle;
        settles+=pose.settle;
        updates+=!pose.settle;
        // Generate once in original vertex order, including adjacent
        // triangles on other pages. No tangent seam at a page boundary.
        std::vector<float> tangents;
        if(!pose.settle)tangents=computeMeshTangents(pose.positions,pose.normals,mesh.uv,mesh.indices);
        for(auto& part:mesh.parts) {
            auto& data=part.payload;
            part.previous=part.bounds;
            auto& b=part.bounds;
            for(size_t j=0;j<data.vertices.size();++j) {
                auto& v=data.vertices[j];
                auto src=3ull*data.source[j];
                const auto& rest=part.rest[j];
                for(size_t k=0;k<3;++k) {
                    v[k]=pose.positions[src+k];
                    v[3+k]=pose.normals[src+k];
                    v[8+k]=pose.settle?v[k]:pose.previous.empty()?rest[k]:pose.previous[src+k];
                    if(!std::isfinite(v[k]) || !std::isfinite(v[3+k]) || !std::isfinite(v[8+k]))
                        throw std::invalid_argument("Invalid evaluated position or normal");
                }
                if(!pose.settle)v[11]=packTangent(tangents.data()+4ull*data.source[j]);
                glm::vec3 p{v[0],v[1],v[2]};
                b.low=j?glm::min(b.low,p):p;
                b.high=j?glm::max(b.high,p):p;
            }
            if(!pose.settle)geometry.updateAreas(part.id,data);
            auto row=pool.find(geometry.key(part.id).name);
            if(!row)throw std::runtime_error("Retired dynamic page");
            jobs.push_back({&part,row->offset});
            total+=48ull*data.vertices.size();
        }
    }
    if(!total)return;
    if(!allocator) {
        owner.queue=device.getQueue(QueueClass::graphics);
        allocator=device.createCommandAllocator(QueueClass::graphics);
        cmd=allocator->createCommandBuffer();
    }
    if(owner.token.isValid())allocator->reset(owner.token);
    if(total>capacity) {
        auto next=device.createBuffer({.size=total,.usage=BufferUsageFlags::transferSrc,
            .memoryUsage=MemoryUsage::cpuToGpu,.debugName="Frontier.Pose"});
        if(next.isNull())throw std::runtime_error("Pose allocation failed");
        if(staging.isValid())device.destroyBuffer(staging);
        staging=next;
        capacity=total;
    }
    auto* out=static_cast<std::byte*>(device.mapBuffer(staging));
    if(!out)throw std::runtime_error("Pose staging map failed");
    for(auto& job:jobs) {
        auto& data=job.part->payload.vertices;
        std::memcpy(out,data.data(),data.size()*48);
        out+=data.size()*48;
    }
    device.unmapBuffer(staging);
    cmd->begin(*allocator);
    using RS=ResourceState;
    const BufferBarrier incoming[]={{pool.arena(),RS::ShaderRead,RS::TransferDst}};
    cmd->resourceBarrier({},incoming);
    auto* enc=cmd->beginComputePass();
    uint64_t offset=0;
    for(auto& job:jobs) {
        auto size=48ull*job.part->payload.vertices.size();
        enc->copyBuffer(staging,offset,pool.arena(),job.dst,size);
        offset+=size;
    }
    cmd->endEncoding();
    const BufferBarrier outgoing[]={{pool.arena(),RS::TransferDst,RS::ShaderRead}};
    cmd->resourceBarrier({},outgoing);
    cmd->end();
    CommandBuffer* list[]={cmd.get()};
    owner.token=owner.queue->submit({.commandBuffers=list,.debugLabel="Frontier.Pose"});
    if(!owner.token.isValid())throw std::runtime_error("Pose submission failed");
    bytes+=total;
    uploads+=jobs.size();
}

void FrontierMotion::finish() {
    if(!pending)return;
    pending=promoted=false;
    for(auto& [index,mesh]:meshes)mesh.changed=false;
}
} // namespace demo::host
