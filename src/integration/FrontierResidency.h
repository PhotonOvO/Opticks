#pragma once
#include "FrontierClusters.h"
#include "FrontierTexturePages.h"
#include "../scene/geometry/MeshLodBuilder.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace demo::host {

// A scene upload is the residency boundary. Retain immutable sources so that
// changing the budget never filters a previously filtered texture or mesh.
struct FrontierResidency {
    ImmutableByteBuffer sourceIndices, sourceTextures;
    std::vector<SceneTexture> textures;
    std::vector<SceneMesh> meshes;
    std::vector<SceneAsset::MeshletPayload> sourceMeshlets;
    uint64_t derivedBytes{}, reducedMeshes{}, reducedTextures{}, triangles{};
    uint64_t clusters{}, sharedEdges{};
    uint64_t residentPages{}, virtualPages{};
    std::vector<uint32_t> layouts;
    bool active{};

    void select(SceneAsset& asset, float pixels, float proxyPixels, uint64_t textureBudget,bool usePages,
                const glm::mat4& view, const glm::mat4& projection, uint32_t height, bool virtualImages=false) {
        triangles=0;
        for(auto& mesh:asset.meshes)triangles+=mesh.indexCount/3;
        if (!active && !pixels && !proxyPixels && !textureBudget && !virtualImages) return;
        if (!active) {
            sourceIndices=asset.indexPayload;
            sourceTextures=asset.texturePayload;
            textures=asset.textures;
            meshes=asset.meshes;
            active=true;
        }
        residentPages=virtualPages=0;
        layouts.assign(textures.size(),0);
        asset.indexPayload=sourceIndices;
        asset.texturePayload=sourceTextures;
        asset.textures=textures;
        asset.meshLodPayloads.clear();
        for(size_t i=0;i<meshes.size();++i){
            asset.meshes[i].indexOffset=meshes[i].indexOffset;
            asset.meshes[i].indexCount=meshes[i].indexCount;
        }
        clusters=sharedEdges=derivedBytes=reducedMeshes=reducedTextures=triangles=0;
        if(pixels || proxyPixels) {
            // The original meshlet commands point into a separate, full-detail
            // index buffer. Only the object stream addresses the resident LODs.
            if(!asset.meshletPayloads.empty())sourceMeshlets=std::move(asset.meshletPayloads);
            geometry(asset,pixels,proxyPixels,view,projection,height);
        } else if(!sourceMeshlets.empty()){
            asset.meshletPayloads=std::move(sourceMeshlets);
        }
        if(textureBudget && textureBudget<sourceTextures.size()) textureMips(asset,textureBudget,usePages);
        for(auto& mesh:asset.meshes) triangles+=mesh.indexCount/3;
    }

private:
    void geometry(SceneAsset& asset,float pixels,float proxyPixels,const glm::mat4& view,
                  const glm::mat4& projection,uint32_t height) {
        // Take the maximum projected scale over every instance of a mesh.
        std::vector<float> density(meshes.size());
        std::vector<bool> locked(meshes.size());
        for(auto& p:asset.primitives){
            if(p.meshIndex>=meshes.size()) continue;
            auto& m=meshes[p.meshIndex];
            auto& row=density[p.meshIndex];
            const auto& world=asset.nodes.at(p.nodeIndex).worldTransform;
            const auto center=view*world*glm::vec4(.5f*(m.localBoundsMin+m.localBoundsMax),1);
            float scale=std::max({glm::length(glm::vec3(world[0])),glm::length(glm::vec3(world[1])),
                                  glm::length(glm::vec3(world[2]))});
            float radius=.5f*glm::length(m.localBoundsMax-m.localBoundsMin)*scale;
            float depth=std::abs(projection[3][3])>.5f ? 1.f : std::max(.0001f,-center.z-radius);
            row=std::max(row,.5f*height*std::abs(projection[1][1])*scale/depth);
            if(p.materialIndex>=0){
                auto& mat=asset.materials.at(p.materialIndex);
                if(mat.alphaMode || mat.transmissionFactor>0 || glm::length(mat.emissiveFactor)>0)
                    locked[p.meshIndex]=true;
            }
        }
        asset.meshLodPayloads.resize(meshes.size());
        std::vector<uint8_t> indices;
        for(size_t i=0;i<meshes.size();++i){
            auto& m=asset.meshes[i];
            auto* src=sourceIndices.data()+m.indexOffset;
            size_t bytes=m.indexCount*4ull;
            const bool eligible=!locked[i] && !m.skinned && !m.dynamicShadowCaster &&
                                !m.alphaMode && m.indexCount>=384;
            auto* vertices=reinterpret_cast<const float*>(asset.vertexPayload.data()+m.vertexOffset);
            std::vector<uint32_t> cut;
            if(eligible && proxyPixels && density[i]>0 && i<sourceMeshlets.size() &&
               !sourceMeshlets[i].meshletData.empty()){
                FrontierClusters dag;
                cut=dag.cut(sourceMeshlets[i],vertices,m.vertexCount,proxyPixels/density[i]);
                clusters+=dag.count();
                sharedEdges+=dag.sharedEdges;
                if(!cut.empty() && cut.size()<m.indexCount){
                    src=reinterpret_cast<const uint8_t*>(cut.data());
                    bytes=cut.size()*4ull;
                    ++reducedMeshes;
                }
            }
            if(proxyPixels){
                m.indexOffset=uint32_t(indices.size());
                m.indexCount=uint32_t(bytes/4);
                indices.insert(indices.end(),src,src+bytes);
            }
            if(!eligible || !pixels)continue;
            auto levels=MeshLodBuilder::build(vertices,m.vertexCount,48,{true,true},
                 reinterpret_cast<const uint32_t*>(src),bytes/4);
            auto& out=asset.meshLodPayloads[i];
            for(size_t j=0;j<levels.levels.size();++j){
                auto& l=levels.levels[j];
                auto first=levels.indices.begin()+l.indexOffset;
                out.levels.push_back({uint32_t(out.indexData.size()),l.indexCount,l.geometricError});
                out.indexData.insert(out.indexData.end(),first,first+l.indexCount);
            }
            derivedBytes+=out.indexData.size()*4ull;
        }
        if(proxyPixels)asset.indexPayload=std::move(indices);
    }

    void textureMips(SceneAsset& asset,uint64_t budget,bool usePages) {
        // Pin encoded containers and coverage maps. Select whole mip levels
        // before allocating the GPU images. Budget refers to base texels only.
        std::vector<bool> pinned(textures.size());
        for(auto& m:asset.materials)
            if(m.alphaMode && m.baseColorTexture>=0)pinned.at(m.baseColorTexture)=true;
        std::vector<bool> base(textures.size()),shared(textures.size());
        for(auto& m:asset.materials){
            if(m.baseColorTexture>=0){
                base.at(m.baseColorTexture)=true;
                if(m.materialWorkflow || m.alphaMode)shared.at(m.baseColorTexture)=true;
            }
            for(int id:{m.normalTexture,m.metallicRoughnessTexture,m.occlusionTexture,m.emissiveTexture})
                if(id>=0)shared.at(id)=true;
        }
        uint64_t resident=sourceTextures.size();
        while(resident>budget){
            SceneTexture* best=nullptr;
            for(size_t i=0;i<textures.size();++i){
                auto& t=asset.textures[i];
                if(pinned[i] || t.isKtx2 || t.mipLevels!=1 || !t.width || !t.height ||
                   t.payloadSize!=uint64_t(t.width)*t.height*4 || t.payloadSize<=4)continue;
                if(!best || t.payloadSize>best->payloadSize)best=&t;
            }
            if(!best)throw std::runtime_error("vt_mb cannot hold pinned textures and the coarsest mip");
            resident-=best->payloadSize;
            best->width=std::max(1u,best->width/2);
            best->height=std::max(1u,best->height/2);
            best->payloadSize=uint64_t(best->width)*best->height*4;
            resident+=best->payloadSize;
        }
        std::vector<uint8_t> data;
        data.reserve(resident);
        float linear[256];
        for(int i=0;i<256;++i){
            float v=i/255.f;
            linear[i]=v<=.04045f?v/12.92f:std::pow((v+.055f)/1.055f,2.4f);
        }
        for(size_t i=0;i<textures.size();++i){
            auto& dst=asset.textures[i];
            auto& src=textures[i];
            if(!src.payloadSize)continue;
            auto* input=sourceTextures.data()+src.payloadOffset;
            dst.payloadOffset=data.size();
            if(dst.payloadSize==src.payloadSize){
                data.insert(data.end(),input,input+src.payloadSize);
                continue;
            }
            ++reducedTextures;
            if(usePages && base[i] && !shared[i]){
                layouts[i]=packBasePages(src,dst,input,data,linear,residentPages,virtualPages);
                if(layouts[i])continue;
            }
            bool srgb=src.format==SceneTextureFormat::rgba8Srgb;
            for(uint32_t y=0;y<dst.height;++y)for(uint32_t x=0;x<dst.width;++x){
                const uint32_t x0=uint64_t(x)*src.width/dst.width,x1=uint64_t(x+1)*src.width/dst.width;
                const uint32_t y0=uint64_t(y)*src.height/dst.height,y1=uint64_t(y+1)*src.height/dst.height;
                glm::vec4 sum(0);
                for(uint32_t v=y0;v<y1;++v)for(uint32_t u=x0;u<x1;++u){
                    auto* rgba=input+(uint64_t(v)*src.width+u)*4;
                    for(int c=0;c<4;++c)sum[c]+=srgb && c!=3 ? linear[rgba[c]] : rgba[c]/255.f;
                }
                sum/=float((x1-x0)*(y1-y0));
                for(int c=0;c<4;++c){
                    float v=sum[c];
                    if(srgb && c!=3)v=v<=.0031308f?12.92f*v:1.055f*std::pow(v,1.f/2.4f)-.055f;
                    data.push_back(uint8_t(std::clamp(v,0.f,1.f)*255+.5f));
                }
            }
        }
        asset.texturePayload=std::move(data);
    }
};
}
