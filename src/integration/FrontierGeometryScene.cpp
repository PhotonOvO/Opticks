#include "FrontierGeometryScene.h"
#include "../scene/geometry/MeshletConverter.h"
#include "../loader/SceneCacheSerializer.h"
#include "../render/gpu_scene/SceneUploadPlan.h"

#include <algorithm>
#include <cstring>
#include <numeric>
#include <random>
#include <stdexcept>

namespace demo::host {
namespace {
namespace fs=std::filesystem;
using Geometry=FrontierGeometry;
void check(bool ok,const char* error) {
    if(!ok)throw std::runtime_error(std::string("Frontier pages: ")+error);
}
std::string key(const Geometry& archive) {
    return "FVGP/"+std::to_string(archive.formatVersion)+"/"+std::to_string(archive.sourceId());
}
void describe(std::vector<GeometryPageRange>& out,std::span<const uint32_t> owners,bool index) {
    const uint32_t stride=index?12:48;
    check(owners.size()<=UINT32_MAX/stride,"range exceeds address space");
    for(uint32_t i=0;i<owners.size();) {
        uint32_t j=i+1;
        while(j<owners.size() && owners[i]==owners[j])++j;
        check(owners[i]!=UINT32_MAX,"missing payload");
        out.push_back({owners[i],stride*i,stride*(j-i),index});
        i=j;
    }
}

void vertex(GltfMeshData& dst,uint32_t slot,const Geometry::Vertex& src) {
    std::copy_n(src.data(),3,dst.positions.data()+3ull*slot);
    std::copy_n(src.data()+3,3,dst.normals.data()+3ull*slot);
    std::copy_n(src.data()+6,2,dst.texCoords.data()+2ull*slot);
    std::copy_n(src.data()+8,4,dst.tangents.data()+4ull*slot);
}
void sizeMesh(GltfMeshData& dst,size_t verts,size_t faces) {
    check(verts<=UINT32_MAX/48 && faces<=UINT32_MAX/12,"mesh size overflow");
    dst.positions.resize(3*verts);
    dst.normals.resize(3*verts);
    dst.texCoords.resize(2*verts);
    dst.tangents.resize(4*verts);
    dst.indices.resize(3*faces);
}
} // namespace

void FrontierGeometryScene::restPose(uint32_t mesh,std::vector<float>& positions,std::vector<float>& normals) const {
    auto& m=archive.meshes()[mesh];
    positions.assign(m.vertices*3ull,0);
    normals.assign(m.vertices*3ull,0);
    for(auto i=m.begin;i<m.end && archive.pages()[i].leaf();++i) {
        auto p=archive.read(i);
        for(size_t j=0;j<p.vertices.size();++j) {
            std::copy_n(p.vertices[j].data(),3,positions.data()+3ull*p.source[j]);
            std::copy_n(p.vertices[j].data()+3,3,normals.data()+3ull*p.source[j]);
        }
    }
}

void FrontierGeometryScene::save(const fs::path& path,const Geometry& archive,GltfModel& scene) {
    check(!fs::exists(path),"scene output already exists");
    for(auto& m:scene.meshes) {
        m.positions.clear();m.normals.clear();m.texCoords.clear();
        m.tangents.clear();m.indices.clear();
    }
    scene.sourcePath=key(archive);
    scene.sourceDirectory.clear();
    scene.dependencies.clear();
    SceneCacheSerializer cache;
    if(!cache.saveCache(path,scene,{}))throw std::runtime_error(cache.getLastError());
}


std::shared_ptr<FrontierGeometryScene> FrontierGeometryScene::load(
    GltfModel& model,const fs::path& metadata,const fs::path& file,std::string_view cut,uint32_t order) {
    auto projection=std::make_shared<FrontierGeometryScene>();
    auto& result=*projection;
    result.archive=Geometry::open(file);
    const auto& archive=result.archive;
    SceneCacheSerializer cache;
    if(!cache.loadCache(metadata,model))throw std::runtime_error(cache.getLastError());
    check(model.sourcePath==key(archive) && model.meshes.size()==archive.meshes().size(),"wrong geometry source");
    result.streaming=cut=="stream";
    check(cut=="roots" || cut=="full" || result.streaming,"expected roots, full or stream");
    result.rootsOnly=cut!="full";
    const auto pages=archive.pages();
    result.ranges.resize(model.meshes.size());
    result.sourceVertices.resize(model.meshes.size());
    std::mt19937 rng(order);
    auto permute=[&](auto& requests) {
        if(order==UINT32_MAX)std::reverse(requests.begin(),requests.end());
        else if(order)std::shuffle(requests.begin(),requests.end(),rng);
    };
    auto fetch=[&](uint32_t id) {
        auto data=archive.read(id);
        ++result.readPages;
        result.readBytes+=pages[id].bytes;
        result.readSequence=(result.readSequence^pages[id].id)*1099511628211ull;
        return data;
    };
    for(size_t i=0;i<model.meshes.size();++i) {
        auto& dst=model.meshes[i];
        const auto& m=archive.meshes()[i];
        check(dst.positions.empty() && dst.normals.empty() && dst.texCoords.empty() &&
              dst.tangents.empty() && dst.indices.empty(),"metadata contained geometry");
        auto& source=result.sourceVertices[i];
        std::vector<uint32_t> vertexOwner,faceOwner;
        std::vector<uint32_t> requests;
        const bool coarse=result.rootsOnly && !pages[m.root].leaf();
        if(coarse) {
            // The parent pages are independent compact uploads. Keeping the
            // source ID also permits a pose update across duplicated borders.
            size_t vertices=0,faces=0;
            std::vector<std::pair<size_t,size_t>> offsets;
            for(uint32_t id=m.root;id<m.end;++id) {
                offsets.emplace_back(vertices,faces);
                vertices+=pages[id].vertices;
                faces+=pages[id].indices/3;
                requests.push_back(id);
            }
            sizeMesh(dst,vertices,faces);
            source.resize(vertices);
            vertexOwner.resize(vertices);faceOwner.resize(faces);
            permute(requests);
            for(auto id:requests) {
                auto data=fetch(id);
                auto [v,f]=offsets[id-m.root];
                for(uint32_t j=0;j<data.vertices.size();++j) {
                    vertex(dst,uint32_t(v+j),data.vertices[j]);
                    source[v+j]=data.source[j];
                    vertexOwner[v+j]=id;
                }
                for(size_t j=0;j<data.indices.size();++j) {
                    dst.indices[f*3+j]=uint32_t(v)+data.indices[j];
                    faceOwner[f+j/3]=id;
                }
            }
        } else {
            // Admit pinned pages first even on an eager full-residency
            // request. Fully refined triangles must keep their source IDs.
            for(auto id=m.root;id<m.end;++id)if(!pages[id].leaf())fetch(id);
            for(auto id=m.begin;id<m.end && pages[id].leaf();++id)requests.push_back(id);
            check(uint64_t(m.vertices)*48<=UINT32_MAX,"invalid vertex count");
            std::vector<Geometry::Vertex> attributes(m.vertices);
            vertexOwner.assign(m.vertices,UINT32_MAX);
            faceOwner.assign(m.indices/3,UINT32_MAX);
            sizeMesh(dst,m.vertices,m.indices/3);
            permute(requests);
            for(auto id:requests) {
                auto data=fetch(id);
                for(size_t j=0;j<data.source.size();++j) {
                    auto s=data.source[j];
                    auto& v=data.vertices[j];
                    check(vertexOwner[s]==UINT32_MAX || !std::memcmp(&attributes[s],&v,48),
                          "conflicting vertex attributes");
                    attributes[s]=v;
                    vertexOwner[s]=std::min(id,vertexOwner[s]);
                }
                for(size_t j=0;j<data.triangles.size();++j) {
                    auto ordinal=data.triangles[j];
                    check(faceOwner[ordinal]==UINT32_MAX,"duplicate triangle");
                    faceOwner[ordinal]=id;
                    for(int k=0;k<3;++k)dst.indices[3*ordinal+k]=data.source[data.indices[j*3+k]];
                }
            }
            // Unreferenced accessor vertices have no page. Compact only
            // those holes, retaining a source-to-render map for motion.
            std::vector<uint32_t> remap(m.vertices,UINT32_MAX);
            for(uint32_t j=0;j<m.vertices;++j)if(vertexOwner[j]!=UINT32_MAX) {
                auto slot=uint32_t(source.size());
                vertex(dst,slot,attributes[j]);
                vertexOwner[slot]=vertexOwner[j];
                remap[j]=slot;
                source.push_back(j);
            }
            if(source.size()!=m.vertices) {
                sizeMesh(dst,source.size(),m.indices/3);
                vertexOwner.resize(source.size());
                for(auto& v:dst.indices)v=remap.at(v);
            }
        }
        result.selected+=uint32_t(requests.size());
        auto& ranges=result.ranges[i];
        describe(ranges,vertexOwner,false);
        describe(ranges,faceOwner,true);
        result.copies+=ranges.size();
        for(auto& r:ranges)result.transferBytes+=r.bytes;
    }
    return projection;
}

void FrontierGeometryScene::clusters(SceneAsset& asset) const {
    // Permanent draw identities for all virtual clusters. Vertices and
    // indices remain absent until the associated upload completes.
    asset.meshletPayloads.resize(asset.meshes.size());
    for(auto& mesh:archive.meshes()) {
        auto& target=asset.meshletPayloads.at(mesh.id-1);
        target.meshletData.resize((mesh.end-mesh.begin)*sizeof(SceneMeshlet));
        for(uint32_t id=mesh.begin;id<mesh.end;++id) {
            const auto& p=archive.pages()[id];
            SceneMeshlet item{};
            const auto mid=.5f*(p.low+p.high);
            item.boundsSphere={mid,glm::length(p.high-mid)};
            item.coneAxisCutoff.w=1; // No reliable cone across a group replacement.
            item.indexCount=p.indices;
            item.localIndex=id-mesh.begin;
            std::memcpy(target.meshletData.data()+item.localIndex*sizeof(item),&item,sizeof(item));
        }
    }
}

void FrontierGeometryScene::bind(const SceneAsset& asset,SceneUploadPlan& plan) const {
    check(ranges.size()==plan.meshes.size() && archive.instances().size()==asset.primitives.size(),
          "mesh or instance count changed");
    for(uint32_t i=0;i<archive.meshes().size();++i) {
        auto& m=archive.meshes()[i];
        for(uint32_t j=0;j<m.instanceCount;++j) {
            auto& b=archive.instances()[m.firstInstance+j];
            auto& p=asset.primitives.at(b.primitive);
            check(p.meshIndex==i && p.nodeIndex==b.node && p.materialIndex==b.material,"wrong material or instance");
        }
    }
    for(auto& m:plan.meshes)m.pageRanges=ranges.at(m.meshIndex);
}
} // namespace demo::host
