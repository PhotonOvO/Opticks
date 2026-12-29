#pragma once

#include "FrontierGeometryScene.h"
#include "../scene/RuntimeSceneUpdate.h"

namespace demo::host {

// Store bind geometry and influences by source vertex, before cluster seams
// duplicate vertices. The per-primitive state owns the submission spans.
class FrontierSkinning {
    struct Primitive {
        uint32_t mesh{}, node{};
        GltfSkinBinding skin;
        std::vector<uint32_t> joints;
        std::vector<glm::mat4> palette;
        std::vector<float> rest, restNormals, previous, positions, normals;
        bool settle{};
        void deform();
    };
    std::vector<Primitive> primitives;
public:
    void bind(const FrontierGeometryScene&, GltfModel&);
    void reset();
    uint32_t evaluate(const SceneAsset&, std::vector<RuntimeDeformation>&);
    bool empty() const { return primitives.empty(); }
};
} // namespace demo::host
