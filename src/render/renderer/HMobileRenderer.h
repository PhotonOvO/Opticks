#pragma once
#include "RendererDisplay.h"
#include "../pipelines/HMobilePipeline.h"

namespace demo
{
	class HMobileRenderer final : public IRenderer
	{
		static constexpr auto backend = rhi::BackendType::metal;
		DeviceSession m_device;
		SceneDevice m_sceneDevice;
		HMobilePipeline m_pipeline;
		FrameSetup m_frame;
		RendererDisplay m_display{m_frame, m_sceneDevice, m_pipeline.m_policy, m_pipeline.m_geometryFeature,
		                          m_pipeline.type, backend};
		std::optional<RendererSettings> m_settings;
		bool m_probeGI{true};

	public:
		explicit HMobileRenderer(ScreenFeatures features = {})
			: HMobileRenderer(nullptr, features) {}

		explicit HMobileRenderer(std::unique_ptr<rhi::Device> source, ScreenFeatures features = {})
			: m_sceneDevice(m_device, backend, std::move(source)),
			  m_pipeline(features),
			  m_frame(m_sceneDevice, m_pipeline) {}

		[[nodiscard]] RendererServices services() noexcept { return m_display.services(); }
		[[nodiscard]] const RendererSupport& support() const noexcept override { return m_display.support(); }

		bool initialize(void* window, rhi::Surface& surface, bool sync, std::unique_ptr<ScreenOverlay> overlay = {}) override
		{
			return m_display.initialize(window, surface, sync, std::move(overlay));
		}
		bool initializeHeadless(rhi::Extent2D size, rhi::TextureFormat format) override
		{
			return m_display.initializeHeadless(size, format);
		}
		void shutdown() override
		{
			m_display.shutdown();
			m_settings.reset();
			m_probeGI = true;
			m_pipeline.m_surfaceFeature.tvb2Enabled = false;
		}
		void resize(rhi::Extent2D size) override { m_display.resize(size); }

		void record(const RenderInput& input, RenderOutput& output) override
		{
			output = {};
			if (!support().initialized || !input.params) return;
			if (input.settings)
			{
				if (const char* error = validateSettings(*input.settings, support()))
				{
					output.diagnostic = error;
					return;
				}
				applyFeatures(*input.settings);
				m_settings = *input.settings;
			}
			m_display.reportFallback(output);
			auto options = input.params->debugOptions;
			if (m_settings)
			{
				const auto& common = m_settings->common;
				if (common.renderScale) options.renderScale = *common.renderScale;
				if (common.taa) options.enableTAA = *common.taa;
				if (common.bloom) options.enableBloom = *common.bloom;
				const auto* config = std::get_if<HMobileSettings>(&m_settings->pipeline);
				if (config && config->sustainedTier)
				{
					options.renderScale = common.renderScale.value_or(0.67f);
					options.enableTAA = common.taa.value_or(true);
					options.enablePostProcessing = true;
					options.upscalingMode = config->metalFX ? 3 : (options.enableTAA ? 1 : 2);
					options.contentRatio = config->dynamicResolution
						? hmobileContentRatio(*config->sustainedTier, options.renderScale) : 1.f;
					options.enableGPUOcclusionCulling = config->opaqueHiZ;
					options.enableGPUMeshletOcclusionCulling = config->opaqueHiZ && options.enableGPUMeshletOcclusionCulling;
					options.frameGeneration = false;
					options.enableGPUFrustumCulling = true;
					options.enableAO = options.enableSSR = false;
					options.enableBloom = common.bloom.value_or(false);
					options.taaCatmullRom = false;
				}
			}
			m_frame.m_lifeOps.selectGraph(m_frame.m_rays ? RenderPath::hybridRT : RenderPath::raster);
			m_frame.m_giOps.prepareLightingFrame();
			auto& surface = m_pipeline.m_surfaceFeature.gbufferPass;
			if (surface) surface->tvb2Triangles = 0;
			m_pipeline.m_radianceCacheFeature.clearTraceMarker();
			output.recorded = m_frame.m_frameOps.render(m_frame.m_lifeOps, *input.params,
			                                             m_settings ? &options : nullptr, &output);
			if (output.recorded && m_settings)
				output.renderExtent = options.activeExtent(output.renderExtent);
			if (output.recorded && m_frame.m_rays)
			{
				output.metalFXWritten = m_pipeline.m_reconstructionFeature.history.frame.metalFxWritten;
				output.probeTraceEncoded = m_pipeline.m_radianceCacheFeature.hardwareTraceEncoded();
#ifdef HMOBILE_CINEMATIC
                if(auto* pass=m_pipeline.m_radianceCacheFeature.flaxDDGIPass.get())
                {
                    output.meteredExposure=pass->meteredExposure();
                    output.reflectionsEncoded=pass->reflected();
                }
#endif
				const auto& stats = m_frame.m_rays->scene.lastUpdate;
				output.rtRevision = stats.revision;
				output.tlasBuilds = stats.tlasBuilds;
				output.tlasRefits = stats.tlasUpdates;
				output.rtInstanceBytes = stats.instanceUploadBytes;
			}
			if (surface && output.recorded) output.tvb2Triangles = surface->tvb2Triangles;
			m_display.publishSubmittedOutput(output);
		}

	private:
		void applyFeatures(const RendererSettings& settings)
		{
			const auto* config = std::get_if<HMobileSettings>(&settings.pipeline);
			if (!config) return;
			auto gi = m_frame.m_giOps.getDDGIConfig();
			if (config->tvb2) m_pipeline.m_surfaceFeature.tvb2Enabled = *config->tvb2;
			if (config->rtgi) gi.rtgiEnabled = *config->rtgi;
			if (config->reflections)
			{
				gi.rtgiReflectionsEnabled = *config->reflections;
				if (*config->reflections) gi.rtgiEnabled = true;
			}
			if (config->rayTracedAO) gi.rtaoEnabled = *config->rayTracedAO;
			if (config->directLighting) gi.hybridRTDirectLightingEnabled = *config->directLighting;
			// The full-resolution ray passes suppress probe updates. Use the
			// probe path only when none of those explicit overrides is active.
			if (config->probeMultiBounce) gi.hardwareProbeMultiBounce = *config->probeMultiBounce;
			if (config->sustainedTier)
			{
				const auto budget = hmobileBudget(*config->sustainedTier);
				gi.maxUpdatedProbesPerFrame = std::clamp(
					config->probeUpdateCap.value_or(budget.probes), 1u, budget.probes);
				gi.probeHistoryWeight = budget.history;
				gi.hardwareProbeMultiBounce = budget.multiBounce && config->probeMultiBounce.value_or(true);
			}
			if (config->probeGI) m_probeGI = *config->probeGI;
			gi.enabled = gi.flaxGIHardwareRayTracing = m_probeGI && m_frame.m_rays
				&& !gi.rtgiEnabled && !gi.rtaoEnabled && !gi.hybridRTDirectLightingEnabled;
			m_frame.m_giOps.setEditableDDGIConfig(gi);
		}
	};
}
