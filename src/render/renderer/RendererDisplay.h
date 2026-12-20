#pragma once
#include "../frame/FrameSetup.h"

namespace demo
{
	class RendererDisplay final
	{
		FrameSetup& frame;
		SceneDevice& device;
		FramePolicy& policy;
		GeometryFeature& geometry;
	public:
		RendererDisplay(FrameSetup& setup, SceneDevice& gpu, FramePolicy& framePolicy, GeometryFeature& geometryFeature,
		                RendererType product, rhi::BackendType backend)
			: frame(setup), device(gpu), policy(framePolicy), geometry(geometryFeature),
			  m_support{.type = product, .backend = backend} {}

		[[nodiscard]] RendererServices services() noexcept
		{
			return {
				.surfaceFactory = &m_surfaceFactory,
				.rendererUi = &m_rendererUi,
				.sceneUpload = &m_sceneUpload,
#if !defined(__ANDROID__)
				.displayControl = &m_displayControl,
				.giDebug = &m_giDebug,
				.referenceControl = &m_referenceControl,
				.shadowDebug = &m_shadowDebug,
				.debugResources = &m_debugResources,
				.telemetry = &m_telemetry,
				.sceneValidation = &m_sceneValidation,
#endif
			};
		}

		[[nodiscard]] const RendererSupport& support() const noexcept { return m_support; }

		[[nodiscard]] bool initialize(void* window, rhi::Surface& surface, bool vSync, std::unique_ptr<ScreenOverlay> overlay = {})
		{
			if (m_support.initialized)
				return false;

			frame.m_lifeOps.init(window, surface, vSync, std::move(overlay));
			m_surface = &surface;
			refreshSupport();
			m_hybridActive = frame.m_frameOps.usesHybridGraph();
#if !defined(__ANDROID__)
			m_debugResources.publish();
#endif
			return true;
		}

		[[nodiscard]] bool initializeHeadless(rhi::Extent2D size, rhi::TextureFormat format)
		{
			if (m_support.initialized || !size.width || !size.height || format == rhi::TextureFormat::undefined)
				return false;
			frame.m_lifeOps.initHeadless(size, format);
			refreshSupport();
			m_hybridActive = frame.m_frameOps.usesHybridGraph();
#if !defined(__ANDROID__)
			m_debugResources.publish();
#endif
			return true;
		}

		void shutdown()
		{
			if (m_support.initialized)
			{
#if !defined(__ANDROID__)
				m_debugResources.invalidate();
#endif
				if (m_surface) frame.m_lifeOps.shutdown(*m_surface);
				else frame.m_lifeOps.shutdownHeadless();
				m_surface = nullptr;
				m_hybridActive = false;
				m_support = {.type = m_support.type, .backend = m_support.backend};
				m_lastFallback = {};
			}
		}

		void resize(rhi::Extent2D size)
		{
			if (m_support.initialized)
			{
#if !defined(__ANDROID__)
				m_debugResources.invalidate();
#endif
				frame.m_lifeOps.resize(size);
				refreshSupport();
				m_hybridActive = frame.m_frameOps.usesHybridGraph();
#if !defined(__ANDROID__)
				m_debugResources.publish();
#endif
			}
		}
		void publishSubmittedOutput(const RenderOutput& output)
		{
#if !defined(__ANDROID__)
			if (output.contentValid && output.submission.isValid()) m_debugResources.publish();
#endif
		}

		void reportFallback(RenderOutput& output)
		{
			if (const auto* reason = frame.m_frameOps.rasterFallbackReason(m_support))
			{
				output.usedRasterFallback = true;
				output.diagnostic = reason;
			}
			if (output.usedRasterFallback && m_lastFallback != output.diagnostic)
				LOGW("[Renderer] %s", output.diagnostic);
			m_lastFallback = output.diagnostic;
		}

	private:
		RendererSupport m_support;
        void refreshSupport()
        {
            m_support = frame.m_giOps.rendererSupport();
            if (frame.program.describe)
                frame.program.describe(m_support, frame.m_frameOps.usesHybridGraph());
        }
		bool m_hybridActive{};
		std::string_view m_lastFallback{};
		SurfaceFactory m_surfaceFactory{device.m_submission};
		SessionRendererUi m_rendererUi{frame.m_uiOps};
		SessionSceneUpload m_sceneUpload{frame.m_giOps, frame.m_sceneOps};
#if !defined(__ANDROID__)
		DisplayControl m_displayControl{device.m_submission, device.m_sceneTargets};
		SessionGiDebug m_giDebug{frame.m_frameOps, frame.m_giOps};
		SessionReferenceControl m_referenceControl{frame.m_giOps};
		ShadowDebug m_shadowDebug{frame.m_lightingOps.getCSMShadowResources()};
		SessionDebugResources m_debugResources{device.m_sceneTargets, frame.m_giOps.getHybridTelemetry(), m_hybridActive, frame.m_plans};
		SessionTelemetry m_telemetry{device.m_submission, device.m_streams, frame.m_plans, policy,
		                                    geometry, frame.m_frameOps.getRuntimeStats()};
		SessionSceneValidation m_sceneValidation{frame.m_sceneOps};
#endif

		rhi::Surface* m_surface{nullptr}; // Borrowed until shutdown, null for headless.
	};
} // namespace demo
