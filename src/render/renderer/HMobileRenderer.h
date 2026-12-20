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
			}
			m_frame.m_lifeOps.selectGraph(m_frame.m_rays ? RenderPath::hybridRT : RenderPath::raster);
			m_frame.m_giOps.prepareLightingFrame();
			output.recorded = m_frame.m_frameOps.render(m_frame.m_lifeOps, *input.params,
			                                             m_settings ? &options : nullptr, &output);
			m_display.publishSubmittedOutput(output);
		}

	private:
		void applyFeatures(const RendererSettings& settings)
		{
			const auto* config = std::get_if<HMobileSettings>(&settings.pipeline);
			if (!config) return;
			auto gi = m_frame.m_giOps.getDDGIConfig();
			if (config->rtgi) gi.rtgiEnabled = *config->rtgi;
			if (config->reflections)
			{
				gi.rtgiReflectionsEnabled = *config->reflections;
				if (*config->reflections) gi.rtgiEnabled = true;
			}
			if (config->rayTracedAO) gi.rtaoEnabled = *config->rayTracedAO;
			if (config->directLighting) gi.hybridRTDirectLightingEnabled = *config->directLighting;
			m_frame.m_giOps.setEditableDDGIConfig(gi);
		}
	};
}
