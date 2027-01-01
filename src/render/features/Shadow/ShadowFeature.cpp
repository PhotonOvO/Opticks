#include "ShadowFeature.h"
#include "../../frame/FrameSubmission.h"
#include "../../view/ClipSpaceConvention.h"
#include "../../../core/logger.h"

namespace demo
{
	void ShadowFeature::initCSMShadowResources(ShadowInputs renderer)
	{
		shutdownCSMShadowResources(renderer);
		const auto toClipSpaceBackend = [](rhi::BackendType backend) noexcept -> clipspace::BackendConvention
		{
			switch (backend)
			{
			case rhi::BackendType::d3d12:
				return clipspace::BackendConvention::d3d12;
			case rhi::BackendType::metal:
				return clipspace::BackendConvention::metal;
			case rhi::BackendType::vulkan:
			default:
				return clipspace::BackendConvention::vulkan;
			}
		};

		try
		{
			const CSMShadowResources::CreateInfo csmInfo{
				#if defined(MGIP_COMPACT_RASTER)
                .cascadeCount = 2,
#else
                .cascadeCount = 4,
#endif
#if defined(MGIP_TRACK_SHADOW_CACHE)
				.cascadeResolution = CSMShadowResources::paddedResolution,
#elif defined(MGIP_RASTER_LOD) && defined(MGIP_TILE_DEPTH)
				.cascadeResolution = CSMShadowResources::mobileResolution,
#else
				.cascadeResolution = 1024,
#endif
				.shadowFormat = rhi::TextureFormat::d32Sfloat,
				.projectionConvention = clipspace::getProjectionConvention(
					toClipSpaceBackend(renderer.submission.getRHIDevice().getBackendInfo().type)),
			};
			LOGI("ShadowFeature: CSM resources begin");
			renderer.submission.executeUploadCommand([&](rhi::CommandBuffer& rhiCmd)
			{
				csmShadowResources.init(renderer.submission.getRHIDevice(), rhiCmd, csmInfo);
			});
			LOGI("ShadowFeature: CSM resources completed");

			for (uint32_t cascadeIndex = 0; cascadeIndex < csmShadowResources.getLayerCount(); ++cascadeIndex)
			{
				csmCascadeViewHandles[cascadeIndex] = renderer.tables.createTextureView(rhi::TextureViewCreateDesc{
					.image = csmShadowResources.getCascadeImage(),
					.format = csmShadowResources.getShadowFormat(),
					.viewType = rhi::ImageViewType::e2D,
					.aspect = rhi::TextureAspect::depth,
					.baseArrayLayer = cascadeIndex,
					.layerCount = 1,
					.debugName = "CSM_CascadeLayerView",
				});
			}
			csmCascadeArrayViewHandle = renderer.tables.createTextureView(rhi::TextureViewCreateDesc{
				.image = csmShadowResources.getCascadeImage(),
				.format = csmShadowResources.getShadowFormat(),
				.viewType = rhi::ImageViewType::e2DArray,
				.aspect = rhi::TextureAspect::depth,
				.baseArrayLayer = 0,
				.layerCount = csmShadowResources.getLayerCount(),
				.debugName = "CSM_CascadeArrayView",
			});
			publishShadowLightingSnapshot(renderer);
		}
		catch (...)
		{
			shutdownCSMShadowResources(renderer);
			throw;
		}
	}

	void ShadowFeature::shutdownCSMShadowResources(ShadowInputs renderer)
	{
		if (csmShadowPass != nullptr)
		{
			csmShadowPass->setBindings({});
		}
		if (shadowAtlasPass != nullptr)
		{
			shadowAtlasPass->setView({});
		}
		renderer.lighting.clearShadowLightingSnapshot();
		if (renderer.submission.hasRHIDevice())
		{
			rhi::Device& device = renderer.submission.getRHIDevice();
			for (rhi::TextureViewHandle& view : csmCascadeViewHandles)
			{
				if (!view.isNull())
				{
					device.destroyTextureView(view);
					view = {};
				}
			}
			if (!csmCascadeArrayViewHandle.isNull())
			{
				device.destroyTextureView(csmCascadeArrayViewHandle);
				csmCascadeArrayViewHandle = {};
			}
		}
		else
		{
			csmCascadeViewHandles.fill({});
			csmCascadeArrayViewHandle = {};
		}
		csmShadowResources.deinit();
	}

	void ShadowFeature::publishShadowLightingSnapshot(ShadowInputs renderer) noexcept
	{
		renderer.lighting.setShadowLightingSnapshot(RasterTypes::ShadowLightingSnapshot{
			.shadowUniforms = csmShadowResources.getShadowUniformsData(),
			.cascadeImage = csmShadowResources.getCascadeImage(),
			.cascadeCount = csmShadowResources.getCascadeCount(),
			.cascadeResolution = csmShadowResources.getCascadeResolution(),
			.shadowFormat = csmShadowResources.getShadowFormat(),
		});
	}

	shaderio::ShadowCullPushConstants ShadowFeature::buildShadowCullPushConstants(
		uint32_t cascadeIndex, uint32_t objectCount) const
	{
		shaderio::ShadowCullPushConstants pushConstants{};
		const shaderio::ShadowUniforms* shadowUniforms = csmShadowResources.getShadowUniformsData();
		if (shadowUniforms == nullptr || cascadeIndex >= csmShadowResources.getCascadeCount()
			|| cascadeIndex >= shaderio::LCascadeCount)
		{
			return pushConstants;
		}

		const CSMShadowResources::CascadeData& cascadeData = csmShadowResources.getCascadeData(cascadeIndex);
		const auto& frustumPlanes = cascadeData.cullingPlanes;
		for (uint32_t planeIndex = 0; planeIndex < shaderio::LGPUCullingFrustumPlaneCount; ++planeIndex)
		{
			pushConstants.frustumPlanes[planeIndex] = frustumPlanes[planeIndex];
		}
		pushConstants.objectCount = objectCount;
		return pushConstants;
	}

	void ShadowFeature::updateCascades(ShadowInputs renderer, const RenderParams& params,
	                                  const shaderio::CameraUniforms& camera,
	                                  glm::vec3 minimum, glm::vec3 maximum, bool valid)
	{
		const shaderio::CameraUniforms shadowFitCamera =
#ifdef MGIP_TILE_DEFERRED
            // Frame recording supplies the original pre-jitter projection.
            // Reconstructing P from VP introduces view-dependent cache misses.
            camera;
#else
            makeUnjitteredShadowFitCamera(camera);
#endif
		std::span<const glm::mat4> shadowCameraPath{};
#ifdef MGIP_TRACK_SHADOW_CACHE
		shadowCameraPath = params.shadowCameraPath;
#endif
		csmShadowResources.updateCascadeMatrices(shadowFitCamera,
		                                           params.lightSettings.direction,
		                                           params.lightSettings.shadowDistance,
		                                           minimum,
		                                           maximum,
		                                           valid,
		                                           params.lightSettings.normalBias, params.dynamicCasterBounds,
		                                           shadowCameraPath);
		publishShadowLightingSnapshot(renderer);
	}
}
