#include "FrontierSkinning.h"

#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_map>

namespace demo::host {
namespace {
void require(bool valid, const char* message) {
    if(!valid) throw std::invalid_argument(message);
}
}

void FrontierSkinning::bind(const FrontierGeometryScene& scene, GltfModel& model) {
    primitives.clear();
    if(std::none_of(model.meshes.begin(), model.meshes.end(),
                    [](const auto& m){return !m.skin.joints.empty();})) return;
    std::unordered_map<int, uint32_t> nodes;
    for(uint32_t i = 0; i < model.nodes.size(); ++i)
        nodes.emplace(model.nodes[i].documentNodeIndex, i);
    for(uint32_t i = 0; i < model.meshes.size(); ++i) {
        auto& src = model.meshes[i];
        if(src.skin.joints.empty()) continue;
        const auto& mesh = scene.archive.meshes()[i];
        require(mesh.instanceCount == 1 && mesh.vertices &&
                src.skin.weights.size() % mesh.vertices == 0 && !src.skin.weights.empty() &&
                src.skin.weights.size() == src.skin.indices.size() &&
                src.skin.joints.size() == src.skin.inverseBind.size(), "Invalid skin topology");
        auto& p = primitives.emplace_back();
        p.mesh = i;
        p.node = scene.archive.instances()[mesh.firstInstance].node;
        require(p.node < model.nodes.size() && model.nodes[p.node].documentNodeIndex == src.documentNodeIndex,
                "Inconsistent skin instance");
        p.skin = std::move(src.skin);
        for(auto joint : p.skin.joints) {
            require(nodes.contains(joint), "Skin joint outside the active scene");
            p.joints.push_back(nodes.at(joint));
        }
        // Metadata can come directly from a .fscene file, bypassing glTF decoding.
        for(size_t v = 0; v < mesh.vertices; ++v) {
            float sum = 0;
            for(size_t row = v; row < p.skin.weights.size(); row += mesh.vertices) {
                for(size_t k = 0; k < 4; ++k) {
                    const float weight = p.skin.weights[row][k];
                    require(p.skin.indices[row][k] < p.joints.size() && weight >= 0, "Invalid skin influence");
                    sum += weight;
                }
            }
            require(std::abs(sum - 1.f) < .0001f, "Unnormalized skin weights");
        }
        scene.restPose(i, p.rest, p.restNormals);
        p.positions.resize(p.rest.size());
        p.normals.resize(p.rest.size());
    }
}

void FrontierSkinning::reset() {
    for(auto& p : primitives) {
        p.palette.clear();
        p.settle = false;
    }
}

void FrontierSkinning::Primitive::deform() {
    previous.swap(positions);
    positions.resize(rest.size());
    const auto count = rest.size() / 3;
    for(size_t v = 0; v < count; ++v) {
        glm::mat4 blend(0.f);
        for(size_t row = v; row < skin.weights.size(); row += count) {
            for(size_t k = 0; k < 4; ++k) {
                const float weight = skin.weights[row][k];
                if(weight > 0) blend += weight * palette[skin.indices[row][k]];
            }
        }
        const auto position = glm::vec3(blend * glm::vec4(glm::make_vec3(rest.data() + 3*v), 1.f));
        const auto linear = glm::mat3(blend);
        require(std::abs(glm::determinant(linear)) > 1e-12f, "Singular skin deformation");
        auto normal = glm::transpose(glm::inverse(linear)) * glm::make_vec3(restNormals.data() + 3*v);
        if(glm::dot(normal, normal) > 0) normal = glm::normalize(normal);
        std::copy_n(glm::value_ptr(position), 3, positions.data() + 3*v);
        std::copy_n(glm::value_ptr(normal), 3, normals.data() + 3*v);
    }
}

uint32_t FrontierSkinning::evaluate(const SceneAsset& asset, std::vector<RuntimeDeformation>& poses) {
    uint32_t updated = 0;
    const auto manual = poses.size();
    for(auto& p : primitives) {
        for(size_t i = 0; i < manual; ++i)
            require(poses[i].node != p.node, "Conflicting evaluated and skeletal poses");
        auto inverse = glm::inverse(asset.nodes.at(p.node).worldTransform);
        std::vector<glm::mat4> next;
        next.reserve(p.joints.size());
        for(size_t i = 0; i < p.joints.size(); ++i)
            next.push_back(inverse * asset.nodes.at(p.joints[i]).worldTransform * p.skin.inverseBind[i]);
        if(next == p.palette) {
            if(p.settle) poses.push_back({p.node, p.positions, p.normals, p.positions, true, p.mesh});
            p.settle = false;
            continue;
        }
        const bool first = p.palette.empty();
        p.palette = std::move(next);
        p.deform();
        // A freshly bound stream has no submitted motion history.
        poses.push_back({p.node, p.positions, p.normals, first ? p.positions : p.previous, false, p.mesh});
        p.settle = true;
        ++updated;
    }
    return updated;
}
} // namespace demo::host
