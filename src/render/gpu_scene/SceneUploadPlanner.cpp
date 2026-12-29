#include "SceneUploadPlanner.h"

#include "../../core/ProfilerMarkers.h"
#include "../../scene/TransformSystem.h"


#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace demo {

namespace {

SceneDrawBucket classifyDrawBucket(int32_t alphaMode)
{
  switch(alphaMode) {
  case 1:
    return SceneDrawBucket::AlphaMask;
  case 2:
    return SceneDrawBucket::Transparent;
  default:
    return SceneDrawBucket::Opaque;
  }
}

SceneUploadPlanValidationResult invalidPlan(
    SceneUploadPlanError code,
    const char* error,
    size_t recordIndex = SceneUploadPlanValidationResult::kNoRecord)
{
  SceneUploadPlanValidationResult result;
  result.valid = false;
  result.code = code;
  result.recordIndex = recordIndex;
  result.error = error;
  return result;
}

std::optional<uint32_t> primitiveIndexForOccurrence(
    const SceneAssetView& asset,
    uint32_t nodeIndex,
    uint32_t meshIndex)
{
  std::optional<uint32_t> result;
  for(uint32_t primitiveIndex = 0;
      primitiveIndex < asset.primitives.size(); ++primitiveIndex) {
    const ScenePrimitive& primitive = asset.primitives[primitiveIndex];
    if(primitive.nodeIndex != nodeIndex || primitive.meshIndex != meshIndex) {
      continue;
    }
    if(result) {
      return std::nullopt;
    }
    result = primitiveIndex;
  }
  return result;
}

std::optional<uint32_t> primitiveIndexForMesh(const SceneAssetView& asset,
                                              uint32_t meshIndex)
{
  std::optional<uint32_t> result;
  for(uint32_t primitiveIndex = 0;
      primitiveIndex < asset.primitives.size(); ++primitiveIndex) {
    if(asset.primitives[primitiveIndex].meshIndex != meshIndex) {
      continue;
    }
    if(result) {
      return std::nullopt;
    }
    result = primitiveIndex;
  }
  return result;
}

}  // namespace

SceneLoadJobGraph SceneUploadPlanner::buildJobGraph(const SceneAssetView& asset,
                                                    const BuildOptions&   options)
{
  VKDEMO_CPU_SCOPE("Scene.UploadPlan.BuildJobGraph");
  SceneLoadJobGraph graph;

  std::vector<uint32_t> textureJobIndices;
  textureJobIndices.reserve(asset.textures.size());
  for(uint32_t textureIndex = 0; textureIndex < asset.textures.size(); ++textureIndex) {
    textureJobIndices.push_back(graph.addJob(SceneLoadJob{SceneLoadJobType::TexturePayload, textureIndex}));
  }

  std::vector<uint32_t> materialJobIndices;
  materialJobIndices.reserve(asset.materials.size());
  for(uint32_t materialIndex = 0; materialIndex < asset.materials.size(); ++materialIndex) {
    const SceneMaterial& material = asset.materials[materialIndex];
    const uint32_t materialJobIndex = graph.addJob(SceneLoadJob{SceneLoadJobType::MaterialRecord, materialIndex});
    materialJobIndices.push_back(materialJobIndex);

    const std::array<int32_t, 5> referencedTextures = {{
        material.baseColorTexture,
        material.normalTexture,
        material.metallicRoughnessTexture,
        material.occlusionTexture,
        material.emissiveTexture,
    }};
    for(const int32_t referencedTexture : referencedTextures) {
      if(referencedTexture >= 0 && static_cast<size_t>(referencedTexture) < textureJobIndices.size()) {
        graph.addDependency(textureJobIndices[static_cast<size_t>(referencedTexture)], materialJobIndex);
      }
    }
  }

  std::vector<uint32_t> meshJobIndices;
  meshJobIndices.reserve(asset.meshes.size());
  for(uint32_t meshIndex = 0; meshIndex < asset.meshes.size(); ++meshIndex) {
    meshJobIndices.push_back(graph.addJob(SceneLoadJob{SceneLoadJobType::MeshPayload, meshIndex}));
  }

  const uint32_t nodeTransformJobIndex = graph.addJob(SceneLoadJob{SceneLoadJobType::NodeTransform, 0});
  const uint32_t instanceBuildJobIndex = graph.addJob(SceneLoadJob{SceneLoadJobType::InstanceBuild, 0});
  graph.addDependency(nodeTransformJobIndex, instanceBuildJobIndex);

  uint32_t boundsBuildJobIndex = std::numeric_limits<uint32_t>::max();
  if(options.buildBounds) {
    boundsBuildJobIndex = graph.addJob(SceneLoadJob{SceneLoadJobType::BoundsBuild, 0});
    graph.addDependency(instanceBuildJobIndex, boundsBuildJobIndex);
  }

  uint32_t descriptorPlanJobIndex = std::numeric_limits<uint32_t>::max();
  if(options.buildDescriptorPlans) {
    descriptorPlanJobIndex = graph.addJob(SceneLoadJob{SceneLoadJobType::DescriptorPlan, 0});
    for(const uint32_t materialJobIndex : materialJobIndices) {
      graph.addDependency(materialJobIndex, descriptorPlanJobIndex);
    }
  }

  if(options.buildDrawPlans) {
    const uint32_t drawPlanJobIndex = graph.addJob(SceneLoadJob{SceneLoadJobType::DrawCommandPlan, 0});
    graph.addDependency(instanceBuildJobIndex, drawPlanJobIndex);
    if(boundsBuildJobIndex != std::numeric_limits<uint32_t>::max()) {
      graph.addDependency(boundsBuildJobIndex, drawPlanJobIndex);
    }
    if(descriptorPlanJobIndex != std::numeric_limits<uint32_t>::max()) {
      graph.addDependency(descriptorPlanJobIndex, drawPlanJobIndex);
    }
    for(const uint32_t meshJobIndex : meshJobIndices) {
      graph.addDependency(meshJobIndex, drawPlanJobIndex);
    }
    for(const uint32_t materialJobIndex : materialJobIndices) {
      graph.addDependency(materialJobIndex, drawPlanJobIndex);
    }
  }

  return graph;
}

SceneLoadJobGraph SceneUploadPlanner::buildJobGraph(const SceneAssetView& asset)
{
  return buildJobGraph(asset, BuildOptions{});
}

SceneUploadPlanValidationResult SceneUploadPlanner::validate(const SceneAssetView& asset,
                                                             const SceneUploadPlan& plan)
{
  VKDEMO_CPU_SCOPE("Scene.UploadPlan.Validate");
  const SceneAssetValidationResult assetValidation = validateSceneAssetView(asset);
  if(!assetValidation.valid) {
    SceneUploadPlanValidationResult result =
        invalidPlan(SceneUploadPlanError::InvalidAsset,
                    "SceneAsset validation failed");
    result.error = assetValidation.error;
    return result;
  }


  std::vector<bool> seenMeshes(asset.meshes.size(), false);
  for(size_t recordIndex = 0; recordIndex < plan.meshes.size(); ++recordIndex) {
    const MeshUploadPlan& meshPlan = plan.meshes[recordIndex];
    if(meshPlan.meshIndex >= asset.meshes.size()) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "mesh upload plan index is out of bounds",
                         recordIndex);
    }
    if(seenMeshes[meshPlan.meshIndex]) {
      return invalidPlan(SceneUploadPlanError::DuplicateIndex,
                         "mesh upload plan repeats a candidate coordinate",
                         recordIndex);
    }
    seenMeshes[meshPlan.meshIndex] = true;
    if(meshPlan.primitiveIndex != std::numeric_limits<uint32_t>::max() &&
       (meshPlan.primitiveIndex >= asset.primitives.size() ||
        asset.primitives[meshPlan.primitiveIndex].meshIndex != meshPlan.meshIndex)) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "mesh does not match scene primitive", recordIndex);
    }
    if(meshPlan.vertexStride != kSceneUploadVertexStride || meshPlan.vertexCount != asset.meshes[meshPlan.meshIndex].vertexCount
       || meshPlan.indexCount != asset.meshes[meshPlan.meshIndex].indexCount) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "mesh upload plan does not match SceneAsset mesh metadata",
                         recordIndex);
    }
    if(!sceneRangeFits(meshPlan.vertexSrcOffset, meshPlan.vertexByteSize, asset.vertexPayload.size())
       || !sceneRangeFits(meshPlan.indexSrcOffset, meshPlan.indexByteSize, asset.indexPayload.size())) {
      return invalidPlan(SceneUploadPlanError::PayloadRange,
                         "mesh upload plan payload range is out of bounds",
                         recordIndex);
    }
  }

  std::vector<bool> seenTextures(asset.textures.size(), false);
  for(size_t recordIndex = 0; recordIndex < plan.textures.size(); ++recordIndex) {
    const TextureUploadPlan& texturePlan = plan.textures[recordIndex];
    if(texturePlan.textureIndex >= asset.textures.size()) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "texture upload plan index is out of bounds",
                         recordIndex);
    }
    if(seenTextures[texturePlan.textureIndex]) {
      return invalidPlan(SceneUploadPlanError::DuplicateIndex,
                         "texture upload plan repeats a candidate coordinate",
                         recordIndex);
    }
    seenTextures[texturePlan.textureIndex] = true;
    const SceneTexture& texture = asset.textures[texturePlan.textureIndex];
    if(texturePlan.width != texture.width || texturePlan.height != texture.height || texturePlan.mipLevels != texture.mipLevels) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "texture upload plan does not match SceneAsset texture metadata",
                         recordIndex);
    }
    if(!sceneRangeFits(texturePlan.payloadSrcOffset, texturePlan.payloadByteSize, asset.texturePayload.size())) {
      return invalidPlan(SceneUploadPlanError::PayloadRange,
                         "texture upload plan payload range is out of bounds",
                         recordIndex);
    }
  }

  std::vector<bool> seenMaterials(asset.materials.size(), false);
  for(size_t recordIndex = 0; recordIndex < plan.materials.size(); ++recordIndex) {
    const MaterialCreatePlan& materialPlan = plan.materials[recordIndex];
    if(materialPlan.materialIndex >= asset.materials.size()) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "material create plan index is out of bounds",
                         recordIndex);
    }
    if(seenMaterials[materialPlan.materialIndex]) {
      return invalidPlan(SceneUploadPlanError::DuplicateIndex,
                         "material create plan repeats a candidate coordinate",
                         recordIndex);
    }
    seenMaterials[materialPlan.materialIndex] = true;
    const int32_t textureRefs[] = {
        materialPlan.baseColorTexture,
        materialPlan.normalTexture,
        materialPlan.metallicRoughnessTexture,
        materialPlan.occlusionTexture,
        materialPlan.emissiveTexture,
    };
    for(const int32_t textureRef : textureRefs) {
      if(textureRef >= 0 && static_cast<size_t>(textureRef) >= asset.textures.size()) {
        return invalidPlan(SceneUploadPlanError::InvalidRecord,
                           "material create plan texture index is out of bounds",
                           recordIndex);
      }
    }
  }

  if(!plan.transforms.worldTransforms.empty() && plan.transforms.worldTransforms.size() != asset.nodes.size()) {
    return invalidPlan(SceneUploadPlanError::InvalidRecord,
                       "transform build plan node count does not match SceneAsset");
  }
  std::vector<bool> seenInstanceIndices(plan.instances.instances.size(), false);
  for(size_t recordIndex = 0; recordIndex < plan.instances.instances.size(); ++recordIndex) {
    const SceneDrawInstance& instance = plan.instances.instances[recordIndex];
    if(instance.instanceIndex >= plan.instances.instances.size()) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "scene draw instance index is out of bounds",
                         recordIndex);
    }
    if(seenInstanceIndices[instance.instanceIndex]) {
      return invalidPlan(SceneUploadPlanError::DuplicateIndex,
                         "scene draw instances repeat an instance coordinate",
                         recordIndex);
    }
    seenInstanceIndices[instance.instanceIndex] = true;
    if(instance.nodeIndex >= asset.nodes.size() || instance.meshIndex >= asset.meshes.size()) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "scene draw instance references an invalid node or mesh",
                         recordIndex);
    }
    if(instance.instanceIndex != recordIndex ||
       (instance.primitiveIndex != std::numeric_limits<uint32_t>::max() &&
        (instance.primitiveIndex >= asset.primitives.size() ||
         asset.primitives[instance.primitiveIndex].meshIndex != instance.meshIndex ||
         asset.primitives[instance.primitiveIndex].nodeIndex != instance.nodeIndex))) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "instance does not match scene primitive or index", recordIndex);
    }
    if(instance.materialIndex != std::numeric_limits<uint32_t>::max() &&
       instance.materialIndex >= asset.materials.size()) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "scene draw instance material index is out of bounds",
                         recordIndex);
    }
  }

  for(size_t recordIndex = 0; recordIndex < plan.cullRecords.size(); ++recordIndex) {
    const InstanceCullRecord& cullRecord = plan.cullRecords[recordIndex];
    if(cullRecord.instanceIndex >= plan.instances.instances.size() || cullRecord.meshIndex >= asset.meshes.size()) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "cull record references an invalid instance or mesh",
                         recordIndex);
    }
    const SceneDrawInstance& instance =
        plan.instances.instances[cullRecord.instanceIndex];
    if(cullRecord.meshIndex != instance.meshIndex) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "cull record mesh differs from its instance",
                         recordIndex);
    }
    if(instance.instanceIndex != cullRecord.instanceIndex) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "cull record references an unordered instance", recordIndex);
    }
  }

  for(size_t recordIndex = 0; recordIndex < plan.descriptorUpdates.size(); ++recordIndex) {
    const DescriptorUpdatePlan& descriptorPlan = plan.descriptorUpdates[recordIndex];
    if(descriptorPlan.materialIndex >= asset.materials.size()) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "descriptor update plan material index is out of bounds",
                         recordIndex);
    }
    if(!seenMaterials[descriptorPlan.materialIndex]) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "descriptor update has no material", recordIndex);
    }
    for(const int32_t textureRef : descriptorPlan.textureIndices) {
      if(textureRef >= 0 && static_cast<size_t>(textureRef) >= asset.textures.size()) {
        return invalidPlan(SceneUploadPlanError::InvalidRecord,
                           "descriptor update plan texture index is out of bounds",
                           recordIndex);
      }
    }
  }

  for(size_t recordIndex = 0; recordIndex < plan.drawCommands.size(); ++recordIndex) {
    const DrawCommandBuildPlan& drawCommand = plan.drawCommands[recordIndex];
    if(drawCommand.instanceIndex >= plan.instances.instances.size() || drawCommand.meshIndex >= asset.meshes.size()) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "draw command plan references an invalid instance or mesh",
                         recordIndex);
    }
    const SceneDrawInstance& instance =
        plan.instances.instances[drawCommand.instanceIndex];
    if(drawCommand.meshIndex != instance.meshIndex ||
       drawCommand.materialIndex != instance.materialIndex) {
      return invalidPlan(
          SceneUploadPlanError::InvalidRecord,
          "draw command mesh or material differs from its instance",
          recordIndex);
    }
    if(drawCommand.materialIndex != std::numeric_limits<uint32_t>::max() &&
       drawCommand.materialIndex >= asset.materials.size()) {
      return invalidPlan(SceneUploadPlanError::InvalidRecord,
                         "draw command plan material index is out of bounds",
                         recordIndex);
    }
  }

  if(plan.meshes.size() != asset.meshes.size() ||
     plan.textures.size() != asset.textures.size() ||
     plan.materials.size() != asset.materials.size()) {
    return invalidPlan(
        SceneUploadPlanError::MissingRequiredResource,
        "upload plan does not cover every candidate resource");
  }

  return {};
}

SceneUploadPlanBuildResult SceneUploadPlanner::build(const SceneAssetView& asset) const
{
  return build(asset, BuildOptions{});
}

SceneUploadPlanBuildResult SceneUploadPlanner::build(const SceneAssetView& asset,
                                                     const BuildOptions& options) const
{
  VKDEMO_CPU_SCOPE("Scene.UploadPlan.Build");
  SceneUploadPlanBuildResult result;
  SceneUploadPlan& plan = result.plan;
  result.jobGraph = buildJobGraph(asset, options);

  plan.meshes.reserve(asset.meshes.size());
  plan.textures.reserve(asset.textures.size());
  plan.materials.reserve(asset.materials.size());

  for(uint32_t textureIndex = 0; textureIndex < asset.textures.size(); ++textureIndex) {
    const SceneTexture& texture = asset.textures[textureIndex];
    plan.textures.push_back(TextureUploadPlan{
        .textureIndex = textureIndex,
        .format = uploadFormat(texture.format),
        .width = texture.width,
        .height = texture.height,
        .mipLevels = texture.mipLevels,
        .payloadKind = texture.isKtx2 ? TexturePayloadKind::Ktx2Container : TexturePayloadKind::RawRgba8,
        .payloadSrcOffset = texture.payloadOffset,
        .payloadByteSize = texture.payloadSize,
    });
  }

  for(uint32_t materialIndex = 0; materialIndex < asset.materials.size(); ++materialIndex) {
    const SceneMaterial& material = asset.materials[materialIndex];
    plan.materials.push_back(MaterialCreatePlan{
        .materialIndex = materialIndex,
        .baseColorFactor = material.baseColorFactor,
        .metallicFactor = material.metallicFactor,
        .roughnessFactor = material.roughnessFactor,
        .normalScale = material.normalScale,
        .occlusionStrength = material.occlusionStrength,
        .transmissionFactor = material.transmissionFactor,
        .layers = material.layers,
        .emissiveFactor = material.emissiveFactor,
        .baseColorTexture = material.baseColorTexture,
        .normalTexture = material.normalTexture,
        .metallicRoughnessTexture = material.metallicRoughnessTexture,
        .occlusionTexture = material.occlusionTexture,
        .emissiveTexture = material.emissiveTexture,
        .alphaMode = material.alphaMode,
        .alphaCutoff = material.alphaCutoff,
        .materialWorkflow = material.materialWorkflow,
        .doubleSided = material.doubleSided,
    });

    if(options.buildDescriptorPlans) {
      plan.descriptorUpdates.push_back(DescriptorUpdatePlan{
          .materialIndex = materialIndex,
          .textureIndices = {{
              material.baseColorTexture,
              material.normalTexture,
              material.metallicRoughnessTexture,
              material.occlusionTexture,
              material.emissiveTexture,
          }},
      });
    }
  }

  for(uint32_t meshIndex = 0; meshIndex < asset.meshes.size(); ++meshIndex) {
    const SceneMesh& mesh = asset.meshes[meshIndex];
    const std::optional<uint32_t> primitiveIndex =
        primitiveIndexForMesh(asset, meshIndex);
    plan.meshes.push_back(MeshUploadPlan{
        .meshIndex = meshIndex,
        .vertexSrcOffset = mesh.vertexOffset,
        .vertexByteSize = static_cast<uint64_t>(mesh.vertexCount) * kSceneUploadVertexStride,
        .indexSrcOffset = mesh.indexOffset,
        .indexByteSize = static_cast<uint64_t>(mesh.indexCount) * sizeof(uint32_t),
        .vertexCount = mesh.vertexCount,
        .indexCount = mesh.indexCount,
        .vertexStride = kSceneUploadVertexStride,
        .indexType = rhi::IndexFormat::uint32,
        .localBoundsMin = mesh.localBoundsMin,
        .localBoundsMax = mesh.localBoundsMax,
        .primitiveIndex = primitiveIndex.value_or(
            std::numeric_limits<uint32_t>::max()),
    });
  }

  plan.transforms.worldTransforms = TransformSystem::buildWorldTransforms(asset);
  plan.instances = TransformSystem::buildInstances(asset, plan.transforms.worldTransforms);
  for(SceneDrawInstance& instance : plan.instances.instances) {
    const std::optional<uint32_t> primitiveIndex =
        primitiveIndexForOccurrence(asset, instance.nodeIndex,
                                    instance.meshIndex);
    instance.primitiveIndex = primitiveIndex.value_or(
        std::numeric_limits<uint32_t>::max());
  }

  if(options.buildBounds) {
    plan.cullRecords = TransformSystem::buildCullRecords(asset, plan.instances);
  }

  if(options.buildDrawPlans) {
    plan.drawCommands.reserve(plan.instances.instances.size());
    for(const SceneDrawInstance& instance : plan.instances.instances) {
      if(instance.materialIndex >= asset.materials.size()) {
        plan.drawCommands.push_back(DrawCommandBuildPlan{
            .instanceIndex = instance.instanceIndex,
            .meshIndex = instance.meshIndex,
            .materialIndex = instance.materialIndex,
            .bucket = SceneDrawBucket::Opaque,
        });
        continue;
      }

      const SceneMaterial& material = asset.materials[instance.materialIndex];
      plan.drawCommands.push_back(DrawCommandBuildPlan{
          .instanceIndex = instance.instanceIndex,
          .meshIndex = instance.meshIndex,
          .materialIndex = instance.materialIndex,
          .bucket = classifyDrawBucket(material.alphaMode),
      });
    }
  }

  const std::vector<uint32_t> orderedJobIndices = result.jobGraph.topologicalOrder();
  result.orderedJobs.reserve(orderedJobIndices.size());
  for(const uint32_t jobIndex : orderedJobIndices) {
    if(jobIndex < result.jobGraph.nodes().size()) {
      result.orderedJobs.push_back(result.jobGraph.nodes()[jobIndex].job);
    }
  }

  return result;
}

}  // namespace demo
