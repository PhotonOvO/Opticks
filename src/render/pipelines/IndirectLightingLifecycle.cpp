#include "IndirectLightingLifecycle.h"
#include "../frame/FrameSubmission.h"
#include "../features/ScreenSpace/ScreenSpaceFeature.h"
#include "../features/Reconstruction/ReconstructionFeature.h"
#include "../features/HybridRT/HybridRTFeature.h"
#include "../features/RadianceCache/RadianceCacheFeature.h"
#include "../features/Shadow/ShadowFeature.h"
#include "../features/HybridRT/FurnaceResources.h"
#include "../resources/EmbeddedShaderLibrary.h"
#include "../resources/ArgumentTables.h"
#include "../../core/ProfilerMarkers.h"
#include <algorithm>
#include <cstdlib>

namespace demo
{
	void IndirectLightingLifecycle::initialize() const
	{
		VKDEMO_CPU_SCOPE("Renderer.InitPostProcessResources");

		if (!m_submission.hasRHIDevice())
		{
			return;
		}
		const uint32_t frameCount = m_submission.getFrameResourceCount();
		if (m_useHybridGraph) m_hybridRTFeature->requireFrameCapacity(frameCount);

		m_screenSpaceFeature.initialize(m_submission.getRHIDevice(), frameCount);
		if (m_useHybridGraph)
		{
			m_reconstructionFeature.history.surface.init(m_submission.getRHIDevice(), frameCount);
			m_radianceCacheFeature.radianceCache.initialize(m_submission.getRHIDevice());
			m_reconstructionFeature.signalReconstruction.initialize(m_submission);
			m_policy.rayScheduler.initialize(m_submission);
			m_hybridRTFeature->stochasticDirectLightFeature.initialize(m_submission);

		}
	}

	void IndirectLightingLifecycle::shutdown() const
	{
		m_screenSpaceFeature.shutdown(m_submission.hasRHIDevice() ? &m_submission.getRHIDevice() : nullptr);
		if (m_submission.hasRHIDevice()) m_targets.shutdown(m_submission.getRHIDevice());
		if (m_useHybridGraph)
		{
			m_reconstructionFeature.history.surface.shutdown();
			m_reconstructionFeature.signalReconstruction.shutdown(m_submission);
			m_policy.rayScheduler.shutdown(m_submission);
			m_hybridRTFeature->stochasticDirectLightFeature.shutdown(m_submission);
		}
		m_shadowFeature.shadowAtlasAllocatedTiles = 0u;
	}

	bool IndirectLightingLifecycle::resize(float scale, bool furnace, const PersistentRenderTargets::Upload& upload) const
	{
		const rhi::Extent2D sceneExtent = m_sceneTargets.getSceneExtent();
		// RTGI trace + denoise targets scale with rtgiResolutionScale, which defaults to 1.0: at 0.5 a
		// mirror's reflected structure cannot exist above half resolution (measured: 47% of the converged
		// reference's detail, -26% peaks, +3.4% -> -8.7% ROI) no matter how the denoiser is tuned.
		// Furnace mode stays 1.0x for exact readback parity.
		float rtgiScaleSetting = scale;
		if (const char* scaleEnv = std::getenv("MGIP_RTGI_SCALE"))
		{
			// Diagnostic: separate "trace resolution" from "reconstruction" on a reflection signal.
			rtgiScaleSetting = std::strtof(scaleEnv, nullptr);
		}
		const float rtgiScale = furnace
			? 1.0f
			: std::clamp(rtgiScaleSetting, 0.5f, 1.0f);
#ifdef HMOBILE_APPLE_TILE
		// Probe tracing owns separate resources. Do not allocate full-resolution
		// reflection, direct-light, denoising and surface-history targets.
		constexpr bool fullScreenRays = false;
#else
		const bool fullScreenRays = m_useHybridGraph;
#endif
		const auto change = m_targets.resize(m_submission.getRHIDevice(), sceneExtent, rtgiScale, upload, fullScreenRays);
		if (change == PersistentRenderTargets::Change::none) return false;
		if (fullScreenRays)
		{
			m_reconstructionFeature.history.resetDenoise();
			const auto traceExtent = m_policy.targets.rtgiTraceExtent;
			m_reconstructionFeature.signalReconstruction.ensureScratchExtent(m_submission, sceneExtent, traceExtent, upload);
			m_policy.rayScheduler.ensureExtent(m_submission, traceExtent);
			m_hybridRTFeature->stochasticDirectLightFeature.ensureExtent(m_submission, sceneExtent, upload);
			if (change == PersistentRenderTargets::Change::traceOnly) return false;
			m_reconstructionFeature.history.surface.resize(sceneExtent, upload);
		}
		return true;
	}

	void IndirectLightingLifecycle::buildPipelines() const
	{
		VKDEMO_CPU_SCOPE("Renderer.InitPostProcessPipelines");
		if (!m_submission.hasRHIDevice())
		{
			return;
		}
#ifdef USE_SLANG
		m_screenSpaceFeature.buildPipelines(m_submission.getRHIDevice());
		if (m_useHybridGraph) m_hybridRTFeature->buildTracePipelines(m_submission.getRHIDevice());
#endif
	}

	void IndirectLightingLifecycle::releasePipelines() const
	{
		m_screenSpaceFeature.releasePipelines(m_submission.getRHIDevice());
		if (m_hybridRTFeature) m_hybridRTFeature->releaseTracePipelines(m_submission.getRHIDevice());
		m_furnace.shutdown(m_submission.getRHIDevice());
	}

}
