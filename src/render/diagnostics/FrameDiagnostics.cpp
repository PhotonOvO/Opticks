#include "../frame/FrameOperations.h"
#include "../frame/FrameTuning.h"
#include <algorithm>

namespace demo
{
	using namespace frame_detail;
	namespace
	{
		uint64_t estimateImageBytes(rhi::Extent2D extent, uint32_t bytesPerPixel)
		{
			return static_cast<uint64_t>(extent.width) * static_cast<uint64_t>(extent.height) * bytesPerPixel;
		}


		uint32_t bytesPerPixelForFormat(rhi::TextureFormat format)
		{
			switch (format)
			{
			case rhi::TextureFormat::bgra8Unorm:
			case rhi::TextureFormat::rgba8Unorm:
			case rhi::TextureFormat::rgba8Srgb:
			case rhi::TextureFormat::r11g11b10Ufloat:
				return 4u;
			case rhi::TextureFormat::rg16Sfloat:
				return 4u;
			case rhi::TextureFormat::rgba16Sfloat:
				return 8u;
			default:
				return 0u;
			}
		}

		uint64_t estimateTextureBytes(rhi::Extent2D extent, rhi::TextureFormat format)
		{
			return static_cast<uint64_t>(extent.width) * static_cast<uint64_t>(extent.height)
				* static_cast<uint64_t>(bytesPerPixelForFormat(format));
		}


		const char* formatDisplayName(rhi::TextureFormat format)
		{
			switch (format)
			{
			case rhi::TextureFormat::bgra8Unorm:
				return "B8G8R8A8_UNORM";
			case rhi::TextureFormat::rgba8Unorm:
				return "R8G8B8A8_UNORM";
			case rhi::TextureFormat::rgba8Srgb:
				return "R8G8B8A8_SRGB";
			case rhi::TextureFormat::rgba16Sfloat:
				return "R16G16B16A16_SFLOAT";
			case rhi::TextureFormat::r11g11b10Ufloat:
				return "B10G11R11_UFLOAT";
			case rhi::TextureFormat::rg16Sfloat:
				return "R16G16_SFLOAT";
			case rhi::TextureFormat::undefined:
				return "Undefined";
			default:
				return "Other";
			}
		}

	}

	void FrameDiagnostics::publish(uint32_t frameIndex, uint32_t safeObjectCount, const RenderParams& gpuParams)
	{
		const rhi::ArgumentTableHandle gpuCullingArgumentTable = m_streams.getGPUCullingArgumentTable(frameIndex);
		{
			m_data.m_runtimeStats.indirectDrawCount = m_data.m_runtimeStats.batchStats.visibleCount;
			m_data.m_runtimeStats.indirectCommandStride = m_streams.getGPUCullingIndirectCommandStride();
			m_data.m_runtimeStats.ownsFullRenderChain = true;
			m_data.m_runtimeStats.hiZGeneration = m_surfaceFeature.hiZDepthPyramid.getGenerationCount();
			m_data.m_runtimeStats.ownsHiZVisibilityChain =
				m_surfaceFeature.hiZDepthPyramid.isValid()
				&& m_surfaceFeature.hiZDepthPyramid.getSourceDepth().index == kPassSceneDepthHandle.index
				&& m_surfaceFeature.hiZDepthPyramid.getSourceDepth().generation == kPassSceneDepthHandle.generation
				&& m_surfaceFeature.hiZDepthPyramid.getLastBoundArgumentTable().index == gpuCullingArgumentTable.index
				&& m_surfaceFeature.hiZDepthPyramid.getLastBoundArgumentTable().generation == gpuCullingArgumentTable.generation
				&& m_surfaceFeature.hiZDepthPyramid.getLastBoundBinding() == 5;
			const HiZDepthPyramid::MobilePolicy& hiZPolicy = m_surfaceFeature.hiZDepthPyramid.getMobilePolicy();
			const rhi::Extent2D hiZSourceExtent = m_surfaceFeature.hiZDepthPyramid.getSourceExtent();
			const rhi::Extent2D hiZPyramidExtent = m_surfaceFeature.hiZDepthPyramid.getExtent();
			m_data.m_runtimeStats.hiZDiagnostics = HiZDiagnostics{
				.sourceWidth = hiZSourceExtent.width,
				.sourceHeight = hiZSourceExtent.height,
				.pyramidWidth = hiZPyramidExtent.width,
				.pyramidHeight = hiZPyramidExtent.height,
				.mipCount = m_surfaceFeature.hiZDepthPyramid.getMipCount(),
				.fullMipCount = m_surfaceFeature.hiZDepthPyramid.getFullMipCount(),
				.policyDownsampleDivisor = hiZPolicy.downsampleDivisor,
				.policyMaxMipCount = hiZPolicy.maxMipCount,
				.policyMinMipSize = hiZPolicy.minMipSize,
				.estimatedMemoryBytes = m_surfaceFeature.hiZDepthPyramid.getEstimatedMemoryBytes(),
				.generation = m_surfaceFeature.hiZDepthPyramid.getGenerationCount(),
				.valid = m_surfaceFeature.hiZDepthPyramid.isValid(),
				.boundForGpuCulling = m_data.m_runtimeStats.ownsHiZVisibilityChain,
				.frustumCullingEnabled = gpuParams.debugOptions.enableGPUFrustumCulling,
				.occlusionCullingEnabled = gpuParams.debugOptions.enableGPUOcclusionCulling,
				.meshletOcclusionEnabled = gpuParams.debugOptions.enableGPUMeshletOcclusionCulling,
				.meshletConeCullingEnabled = gpuParams.debugOptions.enableGPUMeshletConeCulling,
				.depthEpsilon = kHiZDepthEpsilon,
				.conservativeRadiusScale = kHiZConservativeRadiusScale,
				.conservativeRadiusBias = kHiZConservativeRadiusBias,
				.nearRejectEpsilon = kHiZNearRejectEpsilon,
				.largeObjectFootprintThreshold = kHiZLargeObjectFootprintThreshold,
				.fastCameraFallbackDistance = kHiZFastCameraFallbackDistance,
				.cameraDeltaDistance = m_reconstructionFeature.history.frame.lastHiZCameraDeltaDistance,
				.fastCameraFallbackTriggered = m_reconstructionFeature.history.frame.lastHiZFastCameraFallbackTriggered,
			};
			const rhi::Extent2D postExtent = m_sceneTargets.getSceneExtent();
			const rhi::TextureFormat outputFormat = m_sceneTargets.getOutputTextureFormat();
			const rhi::TextureFormat sceneColorFormat = m_sceneTargets.getSceneColorHdrFormat();
			constexpr rhi::TextureFormat kRecommendedMobileHdrFormat = rhi::TextureFormat::rgba16Sfloat;
			m_data.m_runtimeStats.postProcessDiagnostics = PostProcessDiagnostics{
				.displayWidth = m_sceneTargets.getSwapchainExtent().width,
				.displayHeight = m_sceneTargets.getSwapchainExtent().height,
				.internalWidth = postExtent.width,
				.internalHeight = postExtent.height,
				.outputWidth = postExtent.width,
				.outputHeight = postExtent.height,
				.outputFormat = outputFormat,
				.sceneColorFormat = sceneColorFormat,
				.recommendedHdrFormat = kRecommendedMobileHdrFormat,
				.outputFormatName = formatDisplayName(outputFormat),
				.sceneColorFormatName = formatDisplayName(sceneColorFormat),
				.recommendedHdrFormatName = formatDisplayName(kRecommendedMobileHdrFormat),
				.outputMemoryBytes = m_sceneTargets.getOutputTextureEstimatedBytes(),
				.sceneColorMemoryBytes = m_sceneTargets.getSceneColorHdrEstimatedBytes(),
				.recommendedHdrMemoryBytes = estimateTextureBytes(postExtent, kRecommendedMobileHdrFormat),
				.bloomHalfQuarterMemoryBytes = m_sceneTargets.getBloomEstimatedBytes(),
				.fixedExposure = gpuParams.debugOptions.postExposure,
				.adaptiveExposureTarget = gpuParams.debugOptions.exposureTargetLuminance,
				.minAutoExposure = gpuParams.debugOptions.minAutoExposure,
				.maxAutoExposure = gpuParams.debugOptions.maxAutoExposure,
				.bloomIntensity = gpuParams.debugOptions.bloomIntensity,
				.bloomThreshold = gpuParams.debugOptions.bloomThreshold,
				.colorSaturation = gpuParams.debugOptions.colorSaturation,
				.colorContrast = gpuParams.debugOptions.colorContrast,
				.colorGamma = gpuParams.debugOptions.colorGamma,
				.colorLutStrength = gpuParams.debugOptions.colorLutStrength,
				.vignetteIntensity = gpuParams.debugOptions.vignetteIntensity,
				.lensDirtIntensity = gpuParams.debugOptions.lensDirtIntensity,
				.taaBlendWeight = gpuParams.debugOptions.taaBlendWeight,
				.taaJitterScale = gpuParams.debugOptions.taaJitterScale,
				.renderScale = gpuParams.debugOptions.renderScale,
				.upscaleMode = static_cast<uint32_t>(std::max(0, gpuParams.debugOptions.upscalingMode)),
				.hdrSceneColorActive = sceneColorFormat == kRecommendedMobileHdrFormat
				&& !m_data.m_frameTargets.surface.sceneColorHdrImage.isNull()
				&& !m_lightingFeature.lightHdrPipeline.isNull(),
				.mobileHdrRecommended = true,
				.toneMapInLightPass = false,
				.finalColorPassActive = !m_postProcessFeature.finalColorPipeline.isNull(),
				.velocityBufferActive = !m_data.m_frameTargets.temporal.velocityImage.isNull()
				&& !m_surfaceFeature.velocityPipeline.isNull(),
				.taaPassActive = gpuParams.debugOptions.enablePostProcessing
				&& gpuParams.debugOptions.enableTAA
				&& !m_temporal.getTAAResolvePipelineHandle().isNull(),
				.taaHistoryValid = m_reconstructionFeature.history.frame.taaHistoryValid,
				.temporalUpscalingActive = false,
				.internalRenderScaleBlocked = gpuParams.debugOptions.renderScale < 0.999f,
				.exposurePassActive = gpuParams.debugOptions.enablePostProcessing,
				.adaptiveExposureActive = gpuParams.debugOptions.enablePostProcessing
				&& gpuParams.debugOptions.enableAdaptiveExposure,
				.bloomPassActive = gpuParams.debugOptions.enableBloom
				&& gpuParams.debugOptions.enablePostProcessing
				&& !m_postProcessFeature.bloomPrefilterPipeline.isNull()
				&& !m_postProcessFeature.bloomDownsamplePipeline.isNull()
				&& !m_postProcessFeature.bloomUpsamplePipeline.isNull(),
				.colorGradingLutActive = gpuParams.debugOptions.enablePostProcessing
				&& gpuParams.debugOptions.enableColorGrading
				&& gpuParams.debugOptions.colorLutStrength > 0.0f
				&& !m_postProcessFeature.postProcessTargets.colorGradingLutView.isNull(),
				.lensEffectsActive = gpuParams.debugOptions.enablePostProcessing
				&& gpuParams.debugOptions.enableLensEffects,
			};
			const rhi::Extent2D iblExtent = m_peerLighting.getIBLEnvironmentExtent();
			m_data.m_runtimeStats.iblDiagnostics = IBLDiagnostics{
				.width = iblExtent.width,
				.height = iblExtent.height,
				.mipCount = m_peerLighting.getIBLEnvironmentMipCount(),
				.format = m_peerLighting.getIBLEnvironmentFormat(),
				.formatName = formatDisplayName(m_peerLighting.getIBLEnvironmentFormat()),
				.estimatedMemoryBytes = m_peerLighting.getIBLEnvironmentEstimatedBytes(),
				.intensity = gpuParams.debugOptions.iblIntensity,
				.enabled = gpuParams.debugOptions.enableIBL,
				.loaded = m_peerLighting.getIBLEnvironmentLoaded(),
				.fallback = m_peerLighting.getIBLUsingFallback(),
				.irradianceReady = m_lightingFeature.iblResources.isSplitSumReady(),
				.prefilteredReady = m_lightingFeature.iblResources.isSplitSumReady(),
				.brdfLutReady = m_lightingFeature.iblResources.isInitialized(),
				.splitSumReady = m_lightingFeature.iblResources.isSplitSumReady(),
				.debugMode = gpuParams.debugOptions.iblDebugMode,
				.path = m_peerLighting.getIBLEnvironmentPath(),
				.sourceMode = m_lightingFeature.iblResources.isSplitSumReady()
					              ? "split_sum"
					              : (m_peerLighting.getIBLEnvironmentLoaded() ? "equirect_fallback" : "flat_ambient"),
				.status = m_peerLighting.getIBLEnvironmentStatus(),
			};
			if ((m_reconstructionFeature.history.frame.temporalFrameCounter % shaderio::LClusterStatsPeriod) == 0u)
			{
				m_lightingFeature.lightResources.cacheClusterStats(frameIndex);
			}
			const LightingResources::Diagnostics lightDiagnostics = m_lightingFeature.lightResources.getDiagnostics();
			m_data.m_runtimeStats.clusteredLightingDiagnostics = ClusteredLightingDiagnostics{
				.gridX = lightDiagnostics.clusterGridX,
				.gridY = lightDiagnostics.clusterGridY,
				.gridZ = lightDiagnostics.clusterGridZ,
				.clusterCount = lightDiagnostics.clusterCount,
				.maxLightsPerCluster = lightDiagnostics.maxLightsPerCluster,
				.activePointLights = lightDiagnostics.activePointLights,
				.activeSpotLights = lightDiagnostics.activeSpotLights,
				.maxPointLights = lightDiagnostics.maxPointLights,
				.maxSpotLights = lightDiagnostics.maxSpotLights,
				.maxOccupancy = lightDiagnostics.maxOccupancy,
				.overflowClusterCount = lightDiagnostics.overflowClusterCount,
				.appendedLightReferences = lightDiagnostics.appendedLightReferences,
				.clusterMemoryBytes = lightDiagnostics.clusterMemoryBytes,
				.lightMemoryBytes = lightDiagnostics.lightMemoryBytes,
				.enabled = gpuParams.debugOptions.enableClusteredLighting,
				.resourcesOwned = lightDiagnostics.initialized,
				.descriptorsReady = lightDiagnostics.lightingDescriptorsReady && lightDiagnostics.
				clusteredDescriptorsReady,
				.fallbackActive = !gpuParams.debugOptions.enableClusteredLighting || !lightDiagnostics.
				clusteredDescriptorsReady,
			};
			const uint64_t aoBytes = estimateImageBytes(m_screenSpaceFeature.targets.indirectLightingLifecycleHalfExtent, 2u) * 2u;
			const uint64_t ssrBytes = estimateImageBytes(m_screenSpaceFeature.targets.indirectLightingLifecycleHalfExtent, 8u) * 2u;
			m_data.m_runtimeStats.aoReflectionDiagnostics = AOReflectionDiagnostics{
				.aoWidth = m_screenSpaceFeature.targets.indirectLightingLifecycleHalfExtent.width,
				.aoHeight = m_screenSpaceFeature.targets.indirectLightingLifecycleHalfExtent.height,
				.ssrWidth = m_screenSpaceFeature.targets.indirectLightingLifecycleHalfExtent.width,
				.ssrHeight = m_screenSpaceFeature.targets.indirectLightingLifecycleHalfExtent.height,
				.estimatedMemoryBytes = aoBytes + ssrBytes,
				.aoEnabled = gpuParams.debugOptions.enableAO,
				.aoReady = m_screenSpaceFeature.gtaoReady(),
				.ssrEnabled = gpuParams.debugOptions.enableSSR,
				.ssrReady = m_screenSpaceFeature.ssrReady(),
			};
			const uint32_t shadowAtlasTileSize = std::max(1u, m_shadowFeature.shadowAtlasTileSize);
			const uint32_t shadowAtlasCapacity =
				(m_shadowFeature.targets.shadowAtlasExtent.width / shadowAtlasTileSize) * (m_shadowFeature.targets.shadowAtlasExtent.height / shadowAtlasTileSize);
			CSMShadowResources& shadowAtlasCsm = m_peerLighting.getCSMShadowResources();
			const bool shadowAtlasReady = !m_shadowFeature.targets.shadowAtlasView.isNull() && !m_shadowFeature.targets.shadowAtlasImage.isNull()
				&& !m_peerLighting.getCSMShadowPipelineHandle().isNull();
			const bool shadowAtlasHasScene = m_peerVisibility.m_visibilityInputs.usePersistentCullingObjects
				&& m_data.m_sceneView.shadowPackedMeshes != nullptr
				&& m_data.m_sceneView.shadowPackedMeshCount > 0
				&& !m_data.m_sceneView.shadowPackedVertexBuffer.isNull()
				&& !m_data.m_sceneView.shadowPackedIndexBuffer.isNull();
			const uint32_t shadowAtlasExpectedTiles =
				gpuParams.debugOptions.enableShadowAtlas && shadowAtlasReady && shadowAtlasHasScene
					? std::min(shadowAtlasCsm.getCascadeCount(), shadowAtlasCapacity)
					: 0u;
			const std::string shadowAtlasStatus =
				!gpuParams.debugOptions.enableShadowAtlas
					? "Disabled; using CSM fallback"
					: (!shadowAtlasReady
						   ? "Enabled, but atlas image or CSM shadow pipeline is missing; using CSM fallback"
						   : (!shadowAtlasHasScene
							      ? "Enabled and allocated; no packed shadow casters this frame; using CSM fallback"
							      : "Rendering cascade tiles into Renderer shadow atlas; lighting still samples CSM fallback"));
			m_shadowFeature.shadowAtlasAllocatedTiles = shadowAtlasExpectedTiles;
			m_data.m_runtimeStats.shadowAtlasDiagnostics = ShadowAtlasDiagnostics{
				.atlasWidth = m_shadowFeature.targets.shadowAtlasExtent.width,
				.atlasHeight = m_shadowFeature.targets.shadowAtlasExtent.height,
				.tileSize = shadowAtlasTileSize,
				.tileCapacity = shadowAtlasCapacity,
				.allocatedTiles = shadowAtlasExpectedTiles,
				.estimatedMemoryBytes = estimateImageBytes(m_shadowFeature.targets.shadowAtlasExtent, 4u),
				.enabled = gpuParams.debugOptions.enableShadowAtlas,
				.ready = shadowAtlasReady,
				.fallbackToCSM = true,
				.status = shadowAtlasStatus,
			};
			if (m_peerVisibility.m_visibilityInputs.usePersistentCullingObjects
				&& m_streams.getGPUCullingObjectCount(frameIndex) == safeObjectCount && safeObjectCount > 0u)
			{
				m_data.m_runtimeStats.visibilityOwnership = VisibilityOwnership::gpuOwned;
			}
		}
	}
}
