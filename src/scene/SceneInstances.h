#pragma once
#include "../core/Common.h"
#include <cstdint>
#include <limits>
#include <vector>

namespace demo {
struct TransformBuildPlan {
  std::vector<glm::mat4> worldTransforms;
};

struct SceneDrawInstance {
  uint32_t instanceIndex{0};
  uint32_t nodeIndex{0};
  uint32_t meshIndex{0};
  uint32_t materialIndex{0};
  glm::mat4 worldTransform{1.0f};
  uint32_t primitiveIndex{std::numeric_limits<uint32_t>::max()};
};

struct InstanceBuildPlan {
  std::vector<SceneDrawInstance> instances;
};

struct InstanceCullRecord {
  uint32_t instanceIndex{0};
  uint32_t meshIndex{0};
  glm::vec3 worldBoundsMin{0.0f};
  glm::vec3 worldBoundsMax{0.0f};
  glm::vec4 boundingSphere{0.0f};
};

} // namespace demo
