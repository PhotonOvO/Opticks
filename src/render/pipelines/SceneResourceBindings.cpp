#include "SceneResourceBindings.h"
#include "../gpu_scene/SceneResources.h"
#include "../gpu_scene/MeshPool.h"
#include "../features/Lighting/LightResources.h"
#include <algorithm>

namespace demo
{
	void SceneResourceBinding::create(rhi::Device& device, rhi::CommandBuffer& cmd,
	                                                     const SceneCreateParams& params)
	{
		const std::vector<rhi::TextureFormat> colorFormats(params.color.begin(), params.color.end());
		m_resources.init(device, cmd, SceneResources::CreateInfo{
			.size = params.size,
			.color = colorFormats,
			.depth = params.depth,
			.linearSampler = params.linearSampler,
			.imguiRenderer = nullptr,
			.renderScale = params.renderScale,
		});
	}

	void SceneResourceBinding::update(rhi::CommandBuffer& cmd, rhi::Extent2D size,
	                                                     float renderScale)
	{
		m_resources.update(cmd, size, renderScale);
	}

	void SceneResourceBinding::destroy()
	{
		m_resources.deinit();
	}

	SceneTargetView SceneResourceBinding::getTargetView() const
	{
		SceneTargetView view{};
		const SceneResources& scene = m_resources;
		const rhi::Extent2D size = scene.getSize();
		if (size.width == 0u || size.height == 0u)
		{
			return view;
		}
		view.displayExtent = size;
		view.renderExtent = scene.getRenderExtent();
		view.renderScale = scene.getRenderScale();
		for (uint32_t index = 0; index < view.colorImages.size(); ++index)
		{
			view.colorImages[index] = scene.getColorImage(index);
			view.colorViews[index] = scene.getColorImageView(index);
			view.colorFormats[index] = scene.getColorFormat(index);
		}
		view.depthImage = scene.getDepthImage();
		view.depthView = scene.getDepthImageView();
		view.depthFormat = scene.getDepthFormat();
		view.shadowMapImage = scene.getShadowMapImage();
		view.shadowMapView = scene.getShadowMapView();
		view.shadowMapExtent = scene.getShadowMapExtent();
		view.depthPyramidImage = scene.getDepthPyramidImage();
		view.depthPyramidExtent = scene.getDepthPyramidExtent();
		view.depthPyramidMipCount = scene.getDepthPyramidMipCount();
		view.depthPyramidMipViews.resize(view.depthPyramidMipCount);
		for (uint32_t mip = 0; mip < view.depthPyramidMipCount; ++mip)
		{
			view.depthPyramidMipViews[mip] = scene.getDepthPyramidMipView(mip);
		}
		view.outputImage = scene.getOutputTextureImage();
		view.outputView = scene.getOutputTextureView();
		view.outputFormat = scene.getOutputTextureFormat();
		view.outputEstimatedBytes = scene.getOutputTextureEstimatedBytes();
		view.sceneColorHdrImage = scene.getSceneColorHdrImage();
		view.sceneColorHdrView = scene.getSceneColorHdrView();
		view.sceneColorHdrFormat = scene.getSceneColorHdrFormat();
		view.sceneColorHdrEstimatedBytes = scene.getSceneColorHdrEstimatedBytes();
		view.bloomHalfImage = scene.getBloomHalfImage();
		view.bloomHalfView = scene.getBloomHalfView();
		view.bloomHalfExtent = scene.getBloomHalfExtent();
		view.bloomQuarterImage = scene.getBloomQuarterImage();
		view.bloomQuarterView = scene.getBloomQuarterView();
		view.bloomQuarterExtent = scene.getBloomQuarterExtent();
		view.bloomEighthImage = scene.getBloomEighthImage();
		view.bloomEighthView = scene.getBloomEighthView();
		view.bloomEighthExtent = scene.getBloomEighthExtent();
		view.bloomSixteenthImage = scene.getBloomSixteenthImage();
		view.bloomSixteenthView = scene.getBloomSixteenthView();
		view.bloomSixteenthExtent = scene.getBloomSixteenthExtent();
		view.bloomThirtySecondImage = scene.getBloomThirtySecondImage();
		view.bloomThirtySecondView = scene.getBloomThirtySecondView();
		view.bloomThirtySecondExtent = scene.getBloomThirtySecondExtent();
		view.bloomUpsampleSixteenthImage = scene.getBloomUpsampleSixteenthImage();
		view.bloomUpsampleSixteenthView = scene.getBloomUpsampleSixteenthView();
		view.bloomUpsampleSixteenthExtent = scene.getBloomUpsampleSixteenthExtent();
		view.bloomUpsampleEighthImage = scene.getBloomUpsampleEighthImage();
		view.bloomUpsampleEighthView = scene.getBloomUpsampleEighthView();
		view.bloomUpsampleEighthExtent = scene.getBloomUpsampleEighthExtent();
		view.bloomUpsampleQuarterImage = scene.getBloomUpsampleQuarterImage();
		view.bloomUpsampleQuarterView = scene.getBloomUpsampleQuarterView();
		view.bloomUpsampleQuarterExtent = scene.getBloomUpsampleQuarterExtent();
		view.bloomOutputImage = scene.getBloomOutputImage();
		view.bloomOutputView = scene.getBloomOutputView();
		view.bloomOutputExtent = scene.getBloomOutputExtent();
		view.bloomEstimatedBytes = scene.getBloomEstimatedBytes();
		view.colorGradingLutImage = scene.getColorGradingLutImage();
		view.colorGradingLutView = scene.getColorGradingLutView();
		view.colorGradingLutExtent = scene.getColorGradingLutExtent();
		view.velocityImage = scene.getVelocityImage();
		view.velocityView = scene.getVelocityView();
		view.velocityFormat = scene.getVelocityFormat();
		view.velocityEstimatedBytes = scene.getVelocityEstimatedBytes();
		view.sceneColorHistoryImages[0] = scene.getSceneColorHistoryImage(0);
		view.sceneColorHistoryImages[1] = scene.getSceneColorHistoryImage(1);
		view.sceneColorHistoryViews[0] = scene.getSceneColorHistoryView(0);
		view.sceneColorHistoryViews[1] = scene.getSceneColorHistoryView(1);
		view.sceneColorHistoryEstimatedBytes = scene.getSceneColorHistoryEstimatedBytes();
		return view;
	}

	void MeshResourceBindingAdapter::init(
		rhi::Device* device, const upload::StaticBufferUploadPolicy& policy)
	{
		m_resources.init(device, policy);
	}

	void MeshResourceBindingAdapter::deinit()
	{
		m_resources.deinit();
	}

	const MeshRecord* MeshResourceBindingAdapter::tryGet(MeshHandle handle) const
	{
		return m_resources.tryGet(handle);
	}

	uint64_t MeshResourceBindingAdapter::nextRetirementId() const noexcept
	{
		return m_resources.nextRetirementId();
	}

	void MeshResourceBindingAdapter::markUploadSubmitted(
		uint64_t firstId, rhi::SubmissionToken token)
	{
		m_resources.markUploadSubmitted(firstId, token);
	}

	void MeshResourceBindingAdapter::collectCompletedUploads()
	{
		m_resources.collectCompletedUploads();
	}

	bool MeshResourceBindingAdapter::selectCompactIndices(bool compatible)
	{
		return m_resources.selectCompactIndices(compatible);
	}

	void MeshResourceBindingAdapter::reserve(
		uint64_t additionalVertexBytes, uint64_t additionalIndexBytes, rhi::CommandBuffer& cmd)
	{
		m_resources.reserve(additionalVertexBytes, additionalIndexBytes, cmd);
	}

	MeshHandle MeshResourceBindingAdapter::uploadMesh(
		const GltfMeshData& meshData, rhi::CommandBuffer& cmd, BatchUploadContext* batchUpload)
	{
		return m_resources.uploadMesh(meshData, cmd, batchUpload);
	}

	MeshHandle MeshResourceBindingAdapter::uploadMesh(
		const SceneMeshData& meshData, rhi::CommandBuffer& cmd, BatchUploadContext* batchUpload)
	{
		return m_resources.uploadMesh(meshData, cmd, batchUpload);
	}

	MeshHandle MeshResourceBindingAdapter::shareGeometry(MeshHandle source, const glm::mat4& transform)
	{
		return m_resources.shareGeometry(source, transform);
	}

	void MeshResourceBindingAdapter::setMeshAlphaMode(
		MeshHandle handle, int32_t alphaMode, float alphaCutoff)
	{
		m_resources.setMeshAlphaMode(handle, alphaMode, alphaCutoff);
	}

	void MeshResourceBindingAdapter::setMeshMaterialData(
		MeshHandle handle,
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
		int32_t materialWorkflow)
	{
		m_resources.setMeshMaterialData(
			handle, baseColorFactor, baseColorTextureIndex, normalTextureIndex,
			metallicRoughnessTextureIndex, occlusionTextureIndex, emissiveTextureIndex,
			metallicFactor, roughnessFactor, normalScale, occlusionStrength, emissiveFactor,
			materialWorkflow);
	}

	void MeshResourceBindingAdapter::deferStagingBuffer(
		rhi::BufferHandle buffer, uint64_t bytes)
	{
		m_resources.deferStagingBuffer(buffer, bytes);
	}

	void MeshResourceBindingAdapter::destroyMesh(MeshHandle handle)
	{
		m_resources.destroyMesh(handle);
	}

	void MeshResourceBindingAdapter::updateTransform(
		MeshHandle handle, const glm::mat4& transform)
	{
		m_resources.updateTransform(handle, transform);
	}

	void LightResourceBindingAdapter::init(rhi::Device& device,
	                                                          const LightCreateParams& params)
	{
		m_resources.init(device, LightResources::CreateInfo{
			.maxPointLights = params.maxPointLights,
			.maxSpotLights = params.maxSpotLights,
			.frameCount = params.frameCount,
		});
	}

	void LightResourceBindingAdapter::deinit()
	{
		m_resources.deinit();
	}

	void LightResourceBindingAdapter::updatePointLights(
		uint32_t frameIndex, const std::vector<shaderio::LightData>& lights)
	{
		m_resources.updatePointLights(frameIndex, lights);
	}

	void LightResourceBindingAdapter::updateSpotLights(
		uint32_t frameIndex, const std::vector<shaderio::LightData>& lights)
	{
		m_resources.updateSpotLights(frameIndex, lights);
	}

	void LightResourceBindingAdapter::updateCoarseCullingUniforms(
		uint32_t frameIndex, const shaderio::LightCoarseCullingUniforms& uniforms)
	{
		m_resources.updateCoarseCullingUniforms(frameIndex, uniforms);
	}

	rhi::BufferHandle LightResourceBindingAdapter::getPointLightBuffer(
		uint32_t frameIndex) const
	{
		return m_resources.getPointLightBuffer(frameIndex);
	}

	rhi::BufferHandle LightResourceBindingAdapter::getSpotLightBuffer(
		uint32_t frameIndex) const
	{
		return m_resources.getSpotLightBuffer(frameIndex);
	}

	rhi::BufferHandle LightResourceBindingAdapter::getPointCoarseBoundsBuffer(
		uint32_t frameIndex) const
	{
		return m_resources.getPointCoarseBoundsBuffer(frameIndex);
	}

	rhi::BufferHandle LightResourceBindingAdapter::getSpotCoarseBoundsBuffer(
		uint32_t frameIndex) const
	{
		return m_resources.getSpotCoarseBoundsBuffer(frameIndex);
	}

	rhi::BufferHandle LightResourceBindingAdapter::getCoarseCullingUniformBuffer(
		uint32_t frameIndex) const
	{
		return m_resources.getCoarseCullingUniformBuffer(frameIndex);
	}
}
