#pragma once
#include "FrontierGeometry.h"
#include "../loader/GltfLoader.h"

#include <memory>
#include <string_view>

namespace demo {
struct SceneUploadPlan;
namespace host {
// Metadata and textures use the existing typed scene cache. Its geometry
// arrays must be empty, so there is no fallback to the source glTF.
struct FrontierGeometryScene {
    FrontierGeometry archive;
    std::vector<std::vector<GeometryPageRange>> ranges;
    std::vector<std::vector<uint32_t>> sourceVertices;
    uint64_t readBytes{},transferBytes{},readSequence{},copies{};
    uint32_t readPages{},selected{};
    bool rootsOnly{},streaming{};
    void clusters(SceneAsset&) const;
    void restPose(uint32_t mesh,std::vector<float>& positions,std::vector<float>& normals) const;

    static void save(const std::filesystem::path& path,const FrontierGeometry&,GltfModel&);
    static std::shared_ptr<FrontierGeometryScene> load(GltfModel&,const std::filesystem::path& scene,
        const std::filesystem::path& file,std::string_view cut,uint32_t order);
    void bind(const SceneAsset&,SceneUploadPlan&) const;
};
} // namespace host
} // namespace demo
