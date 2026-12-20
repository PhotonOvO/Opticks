#pragma once
#include "RendererDisplay.h"
#include "MobileQuality.h"
#include "../pipelines/MobilePipeline.h"

namespace demo
{
	class MobileRenderer final : public IRenderer
	{
		static rhi::BackendType checkedBackend(rhi::BackendType backend)
		{
			if (!supportsBackend(RendererType::mobile, backend))
				throw std::invalid_argument("Mobile requires Vulkan or Metal 4");
			return backend;
		}
		const rhi::BackendType backend;
		DeviceSession m_device;
		SceneDevice m_sceneDevice;
		MobilePipeline m_pipeline;
		FrameSetup m_frame;
		RendererDisplay m_display{m_frame, m_sceneDevice, m_pipeline.m_policy, m_pipeline.m_geometryFeature,
		                          m_pipeline.type, backend};
		std::optional<RendererSettings> m_settings;

	public:
		explicit MobileRenderer(ScreenFeatures features = {})
			: MobileRenderer(backendFor(RendererType::mobile, rhi::defaultBackend()), features) {}

		explicit MobileRenderer(rhi::BackendType selected, ScreenFeatures features)
			: backend(checkedBackend(selected)), m_sceneDevice(m_device, backend),
			  m_pipeline(features),
			  m_frame(m_sceneDevice, m_pipeline) {}

		explicit MobileRenderer(std::unique_ptr<rhi::Device> source, ScreenFeatures features = {})
			: backend(checkedBackend(source ? source->getBackendInfo().type : backendFor(RendererType::mobile, rhi::defaultBackend()))),
			  m_sceneDevice(m_device, backend, std::move(source)),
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
				m_settings = *input.settings;
			}
			m_display.reportFallback(output);
			auto options = input.params->debugOptions;
			if (m_settings)
			{
				if (const auto* mobile = std::get_if<MobileSettings>(&m_settings->pipeline); mobile && mobile->quality)
                    applyMobileQuality(*mobile->quality, options);
                const auto& common = m_settings->common;
				if (common.renderScale) options.renderScale = *common.renderScale;
				if (common.taa) options.enableTAA = *common.taa;
				if (common.bloom) options.enableBloom = *common.bloom;
				applyOptions(options, *m_settings);
			}
			m_frame.m_lifeOps.selectGraph(RenderPath::raster);
			m_frame.m_giOps.prepareLightingFrame();
			output.recorded = m_frame.m_frameOps.render(m_frame.m_lifeOps, *input.params,
			                                             m_settings ? &options : nullptr, &output);
			m_display.publishSubmittedOutput(output);
		}

	private:
		void applyOptions(DebugPassOptions& options, const RendererSettings& settings) const
		{
			if (const auto* config = std::get_if<MobileSettings>(&settings.pipeline))
			{
				if (config->occlusionCulling) options.enableGPUOcclusionCulling = *config->occlusionCulling;
				if (config->ambientOcclusion) options.enableAO = *config->ambientOcclusion;
				if (config->screenSpaceReflections) options.enableSSR = *config->screenSpaceReflections;
			}
		}
	};
}
