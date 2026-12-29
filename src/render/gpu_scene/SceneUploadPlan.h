#pragma once
#include "../../scene/SceneInstances.h"
#include "../../scene/SceneAsset.h"

#include "../../core/Common.h"
#include "../../rhi/RHITypes.h"


#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace demo {

struct SceneAssetView;

constexpr rhi::TextureFormat uploadFormat(SceneTextureFormat source) noexcept {
  switch (source) {
    case SceneTextureFormat::rgba8Unorm: return rhi::TextureFormat::rgba8Unorm;
    case SceneTextureFormat::rgba8Srgb: return rhi::TextureFormat::rgba8Srgb;
    default: return rhi::TextureFormat::undefined;
  }
}


constexpr uint32_t kSceneUploadVertexStride = 48;

enum class TexturePayloadKind : uint32_t {
  RawRgba8,
  Ktx2Container,
};

struct MeshUploadPlan {
  uint32_t meshIndex{0};
  uint64_t vertexSrcOffset{0};
  uint64_t vertexByteSize{0};
  uint64_t indexSrcOffset{0};
  uint64_t indexByteSize{0};
  uint32_t vertexCount{0};
  uint32_t indexCount{0};
  uint32_t vertexStride{kSceneUploadVertexStride};
  rhi::IndexFormat indexType{rhi::IndexFormat::uint32};
  glm::vec3 localBoundsMin{0.0f};
  glm::vec3 localBoundsMax{0.0f};
  uint32_t primitiveIndex{std::numeric_limits<uint32_t>::max()};
  std::vector<GeometryPageRange> pageRanges;
};

struct TextureUploadPlan {
  uint32_t textureIndex{0};
  rhi::TextureFormat format{rhi::TextureFormat::undefined};
  uint32_t width{0};
  uint32_t height{0};
  uint32_t mipLevels{1};
  TexturePayloadKind payloadKind{TexturePayloadKind::RawRgba8};
  uint64_t payloadSrcOffset{0};
  uint64_t payloadByteSize{0};
};

struct MaterialCreatePlan {
  uint32_t materialIndex{0};
  glm::vec4 baseColorFactor{1.0f};
  float metallicFactor{1.0f};
  float roughnessFactor{1.0f};
  float normalScale{1.0f};
  float occlusionStrength{1.0f};
  float transmissionFactor{0.0f};
  MaterialLayers layers{};
  glm::vec3 emissiveFactor{0.0f};
  int32_t baseColorTexture{-1};
  int32_t normalTexture{-1};
  int32_t metallicRoughnessTexture{-1};
  int32_t occlusionTexture{-1};
  int32_t emissiveTexture{-1};
  int32_t alphaMode{0};
  float alphaCutoff{0.5f};
  int32_t materialWorkflow{0};
  bool doubleSided{false};
};

struct DescriptorUpdatePlan {
  uint32_t materialIndex{0};
  std::array<int32_t, 5> textureIndices{{-1, -1, -1, -1, -1}};
};

enum class SceneDrawBucket : uint32_t {
  Opaque,
  AlphaMask,
  Transparent,
};

struct DrawCommandBuildPlan {
  uint32_t instanceIndex{0};
  uint32_t meshIndex{0};
  uint32_t materialIndex{0};
  SceneDrawBucket bucket{SceneDrawBucket::Opaque};
};

struct SceneUploadPlan {
  std::vector<MeshUploadPlan> meshes;
  std::vector<TextureUploadPlan> textures;
  std::vector<MaterialCreatePlan> materials;
  TransformBuildPlan transforms;
  InstanceBuildPlan instances;
  std::vector<InstanceCullRecord> cullRecords;
  std::vector<DescriptorUpdatePlan> descriptorUpdates;
  std::vector<DrawCommandBuildPlan> drawCommands;
  // Runtime upload policy only. The source payload remains a single RGBA8 level.
  bool generateMaterialMips{false};
  // Software virtual images occupy their original descriptor. A table
  // points into a separate physical atlas. Both must bypass mip generation.
  enum class Role : uint8_t { ordinary, table, atlas };
  std::vector<Role> textureRoles;
  // Only a packed rectangle of initial contents travels through staging.
  struct Placement {uint32_t width{},height{},tiles{};};
  std::vector<Placement> placements;
  Role role(size_t i) const noexcept {return i<textureRoles.size()?textureRoles[i]:Role::ordinary;}
};

enum class SceneUploadPlanError : uint8_t {
  None = 0,
  InvalidAsset = 1,
  DuplicateIndex = 6,
  InvalidRecord = 7,
  PayloadRange = 8,
  MissingRequiredResource = 9,
};

struct SceneUploadPlanValidationResult {
  static constexpr size_t kNoRecord = std::numeric_limits<size_t>::max();

  bool valid{true};
  SceneUploadPlanError code{SceneUploadPlanError::None};
  size_t recordIndex{kNoRecord};
  std::string error;
};

}  // namespace demo
