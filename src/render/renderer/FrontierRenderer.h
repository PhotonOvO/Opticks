#pragma once
#include "RendererDisplay.h"
#include "../pipelines/FrontierPipeline.h"

namespace demo
{
	class FrontierRenderer final : public IRenderer
	{
		static rhi::BackendType checkedBackend(rhi::BackendType selected)
		{
			if (!supportsBackend(RendererType::frontier, selected))
				throw std::invalid_argument("Frontier requires D3D12 or Metal 4");
			return selected;
		}
		const rhi::BackendType backend;
		DeviceSession m_device;
		SceneDevice m_sceneDevice;
		FrontierPipeline m_pipeline;
		FrameSetup m_frame;
		RendererDisplay m_display{m_frame, m_sceneDevice, m_pipeline.m_policy, m_pipeline.m_geometryFeature,
		                          m_pipeline.type, backend};
		std::optional<RendererSettings> m_settings;

	public:
		explicit FrontierRenderer(ScreenFeatures features = {})
			: FrontierRenderer(backendFor(RendererType::frontier, rhi::defaultBackend()), features) {}

		explicit FrontierRenderer(rhi::BackendType selected, ScreenFeatures features)
			: backend(checkedBackend(selected)), m_sceneDevice(m_device, backend),
			  m_pipeline(features),
			  m_frame(m_sceneDevice, m_pipeline) {
            m_sceneDevice.m_sceneTargets.m_requireMaterialAlpha = true;
            m_pipeline.lighting = &m_frame.m_giOps;
        }

		explicit FrontierRenderer(std::unique_ptr<rhi::Device> source, ScreenFeatures features = {})
			: backend(checkedBackend(source ? source->getBackendInfo().type :
			                         backendFor(RendererType::frontier, rhi::defaultBackend()))),
			  m_sceneDevice(m_device, backend, std::move(source)),
			  m_pipeline(features),
			  m_frame(m_sceneDevice, m_pipeline) {
            m_sceneDevice.m_sceneTargets.m_requireMaterialAlpha = true;
            m_pipeline.lighting = &m_frame.m_giOps;
        }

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
			m_pipeline.m_policy.onSubmission = {};
            m_pipeline.hybrid.shutdown();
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
				applyOptions(options, *m_settings);
			}
			auto& hybrid=m_pipeline.hybrid;
            const auto* product=m_settings?std::get_if<FrontierSettings>(&m_settings->pipeline):nullptr;
            const auto previous=hybrid.settings;
            hybrid.settings=product?product->hybrid:FrontierHybridSettings{};
            hybrid.cameraCut=input.params->cameraCutSerial;
            options.frontierMaterials=product && product->tvb2 && product->materialBins;
            if(hybrid.settings.enabled){
                // The split traversal consumes the per-lobe scheduling queues.
                if(hybrid.settings.wavefront){
                    hybrid.settings.adaptive=true;
                    hybrid.settings.compact=true;
                }
                // Raster offsets exceeding the ray bias cause self-shadowing
                // against the shared BLAS. Only use nearly lossless refinements.
                options.frontierLodWorldLimit=std::max(1.e-7f,.25f*hybrid.settings.bias);
                options.frontierObjectMotion=hybrid.settings.objectMotion;
                options.frontierCompact=options.frontierMaterials;
                if(hybrid.settings.frameBudgetMs>0)hybrid.settings.resolutionBudgetMs=hybrid.settings.frameBudgetMs;
                if(hybrid.settings.resolutionBudgetMs>0) hybrid.settings.upscale=true;
                options.renderScale=hybrid.selectScale(options.renderScale);
                const auto view=hybrid.settings.view;
                // The same resolve provides native AA and reconstruction below display resolution.
                options.frontierUpscale=!options.frontierAov && hybrid.settings.upscale && (view==0 || view==12 || view==13);
                hybrid.settings.upscale=options.frontierUpscale;
                if(options.frontierUpscale) options.renderScale=std::max(.5f,options.renderScale);
                options.enableTAA=false;
                options.enableSSR=false;
                options.enableAO=false;
                options.upscalingMode=0;
            }
            const auto path = m_pipeline.requestedPath();
            options.frontierNativeAA=path==RenderPath::raster && options.enableTAA && options.renderScale==1.f;
#ifdef DEMO_FRONTIER_VB2
            m_pipeline.m_surfaceFeature.frontierVisibilityEnabled = product && product->tvb2;
#else
            m_pipeline.m_surfaceFeature.tvb2Enabled = product && product->tvb2;
#endif
            m_pipeline.m_policy.externalRayLighting = path == RenderPath::hybridRT;
            if (path != RenderPath::hybridRT) hybrid.deactivate();
            if (path != m_frame.m_lifeOps.activePath) {
                auto& history=m_pipeline.m_reconstructionFeature.history;
                history.resetTAA();
                history.resetMetalFx();
            }
            const bool storageChanged=previous.upscale!=hybrid.settings.upscale || previous.worldCache!=hybrid.settings.worldCache ||
                previous.adaptive!=hybrid.settings.adaptive || previous.pathReuse!=hybrid.settings.pathReuse ||
                previous.guiding!=hybrid.settings.guiding;
            if(path==RenderPath::hybridRT && storageChanged && m_frame.m_lifeOps.activePath==path)
                m_frame.m_lifeOps.buildGraph(path);
            else m_frame.m_lifeOps.selectGraph(path);
			m_frame.m_giOps.prepareLightingFrame();
            auto& surface = m_pipeline.m_surfaceFeature.gbufferPass;
            hybrid.compactSurfaceSlot = surface ? &surface->frontierSurface : nullptr;
            if (surface)
            {
                surface->frontierVisibilityRecorded = surface->asyncVisibility = false;
                surface->tvb2Triangles = 0;
                surface->frontierSurface={};
            }
            auto& atlas = m_pipeline.m_shadowFeature.shadowAtlasPass;
            if (atlas) atlas->computeRecorded = false;
			output.recorded = m_frame.m_frameOps.render(m_frame.m_lifeOps, *input.params,
			                                             m_settings ? &options : nullptr, &output);
            if (output.recorded && surface) output.tvb2Triangles = surface->tvb2Triangles;
            if (output.recorded && hybrid.settings.enabled) output.denoiser = hybrid.denoiser;
            output.frontierVisibilityRecorded = output.recorded && surface && surface->frontierVisibilityRecorded;
            output.computeAtlas = output.recorded && atlas && atlas->computeRecorded;
            output.frontierHistoryWritten = output.recorded && path==RenderPath::raster &&
                m_pipeline.m_reconstructionFeature.history.frame.taaHistoryWrittenThisFrame;
            output.frontierReconstruction = output.recorded && path==RenderPath::hybridRT && options.frontierUpscale;
            output.asyncVisibility = output.frontierVisibilityRecorded && surface->asyncVisibility;
			m_display.publishSubmittedOutput(output);
		}

	private:
		void applyFeatures(const RendererSettings& settings)
		{
			const auto* config = std::get_if<FrontierSettings>(&settings.pipeline);
			if (!config || !(config->rtgi || config->reflections || config->rayTracedAO || config->directLighting)) return;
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

		void applyOptions(DebugPassOptions& options, const RendererSettings& settings) const
		{
			if (const auto* config = std::get_if<FrontierSettings>(&settings.pipeline))
			{
				if (config->clusteredLighting) options.enableClusteredLighting = *config->clusteredLighting;
				if (config->shadowAtlas) options.enableShadowAtlas = *config->shadowAtlas;
			}
		}
	};
}
