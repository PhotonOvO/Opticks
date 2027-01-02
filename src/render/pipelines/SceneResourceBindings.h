#pragma once

#include "../resources/PipelineResources.h"

namespace demo
{
	class SceneResources;
	class MeshPool;
	class LightResources;

	// These services borrow the resource owners directly for the device lifetime.
	class SceneResourceBinding final : public ISceneResourceBinding
	{
	public:
		explicit SceneResourceBinding(SceneResources& resources) noexcept : m_resources(resources) {}
		void create(rhi::Device& device, rhi::CommandBuffer& cmd,
		            const SceneCreateParams& params) override;
		void update(rhi::CommandBuffer& cmd, rhi::Extent2D size, float renderScale) override;
		void destroy() override;
		[[nodiscard]] SceneTargetView getTargetView() const override;

	private:
		SceneResources& m_resources;
	};

	class MeshResourceBindingAdapter final : public IMeshResourceBinding
	{
	public:
		explicit MeshResourceBindingAdapter(MeshPool& resources) noexcept : m_resources(resources) {}
		void init(rhi::Device* device, const upload::StaticBufferUploadPolicy& policy) override;
		void deinit() override;
		[[nodiscard]] const MeshRecord* tryGet(MeshHandle handle) const override;
		[[nodiscard]] uint64_t nextRetirementId() const noexcept override;
		void markUploadSubmitted(uint64_t firstId, rhi::SubmissionToken token) override;
		void collectCompletedUploads() override;
		[[nodiscard]] bool selectCompactIndices(bool compatible) override;
		void reserve(uint64_t additionalVertexBytes, uint64_t additionalIndexBytes,
		             rhi::CommandBuffer& cmd) override;
		MeshHandle uploadMesh(const GltfMeshData& meshData, rhi::CommandBuffer& cmd,
		                      BatchUploadContext* batchUpload) override;
		MeshHandle uploadMesh(const SceneMeshData& meshData, rhi::CommandBuffer& cmd,
		                      BatchUploadContext* batchUpload) override;
		MeshHandle shareGeometry(MeshHandle source, const glm::mat4& transform) override;
		void setMeshAlphaMode(MeshHandle handle, int32_t alphaMode, float alphaCutoff) override;
		void setMeshMaterialData(MeshHandle handle,
		                         const glm::vec4& baseColorFactor,
		                         int32_t baseColorTextureIndex,
		                         int32_t normalTextureIndex,
		                         int32_t metallicRoughnessTextureIndex,
		                         int32_t occlusionTextureIndex,
		                         int32_t emissiveTextureIndex,
		                         float metallicFactor,
		                         float roughnessFactor,
		                         float normalScale,
		                         float occlusionStrength,
		                         const glm::vec4& emissiveFactor,
		                         int32_t materialWorkflow) override;
		void deferStagingBuffer(rhi::BufferHandle buffer, uint64_t bytes) override;
		void destroyMesh(MeshHandle handle) override;
		void updateTransform(MeshHandle handle, const glm::mat4& transform) override;

	private:
		MeshPool& m_resources;
	};

	class LightResourceBindingAdapter final : public ILightResourceBinding
	{
	public:
		explicit LightResourceBindingAdapter(LightResources& resources) noexcept : m_resources(resources) {}
		void init(rhi::Device& device, const LightCreateParams& params) override;
		void deinit() override;
		void updatePointLights(uint32_t frameIndex,
		                       const std::vector<shaderio::LightData>& lights) override;
		void updateSpotLights(uint32_t frameIndex,
		                      const std::vector<shaderio::LightData>& lights) override;
		void updateCoarseCullingUniforms(
			uint32_t frameIndex, const shaderio::LightCoarseCullingUniforms& uniforms) override;
		[[nodiscard]] rhi::BufferHandle getPointLightBuffer(uint32_t frameIndex) const override;
		[[nodiscard]] rhi::BufferHandle getSpotLightBuffer(uint32_t frameIndex) const override;
		[[nodiscard]] rhi::BufferHandle getPointCoarseBoundsBuffer(uint32_t frameIndex) const override;
		[[nodiscard]] rhi::BufferHandle getSpotCoarseBoundsBuffer(uint32_t frameIndex) const override;
		[[nodiscard]] rhi::BufferHandle getCoarseCullingUniformBuffer(uint32_t frameIndex) const override;

	private:
		LightResources& m_resources;
	};
}
