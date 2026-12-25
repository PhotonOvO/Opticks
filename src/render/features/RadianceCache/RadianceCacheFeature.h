#pragma once

#include "../../renderer/DDGIConfig.h"
#include "../../resources/FlaxDDGIResources.h"
#include "../../raytracing/RadianceCache.h"
#include "../../raytracing/SHaRCRenderer.h"
#include "../../graph/PassExecutor.h"
#include "../../renderer/RenderTypes.h"
#include "SHaRCUpdatePass.h"
#include "SHaRCResolvePass.h"
#include "GlobalSDFPass.h"
#include "SurfaceAtlasResources.h"
#include "FlaxDDGIPass.h"
#include <memory>
#include <vector>

namespace demo
{

	struct RadianceCacheFeature
	{
        void setProbeSchedule(const FeatureSchedule& schedule, const IntroFrameSchedule& intro)
        {
            flaxDDGIPass->setFrameInputs(&schedule, &intro);
        }
        bool hasProbes() const { return bool(flaxDDGIPass); }
        bool hardwareTraceEncoded() const { return flaxDDGIPass && flaxDDGIPass->hardwareTraceEncoded(); }
        void clearTraceMarker() { if (flaxDDGIPass) flaxDDGIPass->clearTraceMarker(); }
        bool hasCacheUpdate() const { return bool(sharcUpdatePass); }
        bool hasCacheResolve() const { return bool(sharcResolvePass); }
        bool hasGlobalSdf() const { return bool(globalSDFPass); }
        bool probesReady() const { return flaxDDGIPass && flaxDDGIPass->isReady(); }
        void resetProbes() { if (flaxDDGIPass) flaxDDGIPass->requestRuntimeReset(); }
        FlaxGIOutputSnapshot lightingSnapshot(const DebugPassOptions& options, uint64_t frame) const
        {
            return flaxDDGIPass ? flaxDDGIPass->getLightingOutputSnapshot(options, frame) : FlaxGIOutputSnapshot{};
        }
        rhi::TextureViewHandle probeData() const { return flaxDDGIPass->getProbesDataView(); }
        rhi::TextureViewHandle probeDistance(uint32_t parity) const { return flaxDDGIPass->getProbesDistanceOutputView(parity); }
        rhi::TextureViewHandle probeIrradiance(uint32_t parity) const { return flaxDDGIPass->getProbesIrradianceOutputView(parity); }

		void createPasses(FlaxDDGIPass::Bindings flaxDDGIPassBindings)
		{
			globalSDFPass = std::make_unique<GlobalSDFPass>();
			flaxDDGIPass = std::make_unique<FlaxDDGIPass>(std::move(flaxDDGIPassBindings));
		}

		void createRayPasses(SHaRCUpdatePass::Bindings sharcUpdatePassBindings)
		{
			sharcUpdatePass = std::make_unique<SHaRCUpdatePass>(std::move(sharcUpdatePassBindings));
			sharcResolvePass = std::make_unique<SHaRCResolvePass>();
		}

		void bindGlobalSDFInputs(GlobalSDFPass::Bindings view)
		{
			globalSDFPass->setBindings(view);
		}

		void bindFlaxDDGIInputs(FlaxDDGIView view)
		{
			view.flaxResources = &flaxDDGIResources;
			view.config = &ddgiConfig;
			view.cascadeDescs = &flaxDDGICascades;
			view.sdfPass = globalSDFPass.get();
			view.atlasPass = &surfaceAtlasResources;
			view.radianceSources = &flaxRadianceSources;
			view.lastCameraPosition = flaxLastCameraPosition;
			view.cachedLightDirection = cachedLightDirection;
			view.cachedLightColor = cachedLightColor;
			flaxDDGIPass->setView(view);
		}

		void bindSharcResolveInputs(SHaRCResolvePass::Bindings view)
		{
			view.sharcRenderer = &sharcRenderer;
			sharcResolvePass->setBindings(view);
		}

		void bindSharcUpdateInputs(SHaRCUpdateView view)
		{
			view.sharcRenderer = &sharcRenderer;
			view.config = &ddgiConfig;
			sharcUpdatePass->setView(view);
		}

		[[nodiscard]] uint32_t initializeProbes(rhi::Device&, const DDGIConfig&);
		void shutdownProbes();

		[[nodiscard]] FlaxGIOutputSelection publishedOutput() const
		{
			return flaxDDGIPass ? flaxDDGIPass->getPublishedOutputSelection() : FlaxGIOutputSelection{};
		}
		DDGIConfig ddgiConfig{};
		SHaRCRenderer sharcRenderer{};
		FlaxDDGIResources flaxDDGIResources;
		SurfaceAtlasResources surfaceAtlasResources;
		std::vector<DDGICascadeDesc> flaxDDGICascades;
		std::vector<uint32_t> flaxCascadeFrameCounters;
		glm::vec3 flaxLastCameraPosition{0.0f};
		bool flaxCascadesNeedUpdate{true};
		glm::vec3 cachedLightDirection{0.4f, 0.7f, 0.3f};
		glm::vec3 cachedLightColor{0.7f, 0.55f, 0.35f};
		bool cachedFlaxLightValid{false};
		GlobalSDFMeshEntry ddgiMeshSDFEntry{};
		bool ddgiMeshSDFLoaded{false};
		std::string ddgiMeshSDFPath;
		RadianceCache radianceCache{};
		std::vector<shaderio::FlaxDDGIRadianceSource> flaxRadianceSources;
		std::unique_ptr<SHaRCUpdatePass> sharcUpdatePass;
		std::unique_ptr<SHaRCResolvePass> sharcResolvePass;
		std::unique_ptr<GlobalSDFPass> globalSDFPass;
		std::unique_ptr<FlaxDDGIPass> flaxDDGIPass;

		void scheduleProbes(PassExecutor& graph) const
		{
			graph.addPass(*globalSDFPass);
			graph.addPass(*flaxDDGIPass);
		}

		void scheduleCache(PassExecutor& graph) const
		{
			graph.addPass(*sharcUpdatePass);
			graph.addPass(*sharcResolvePass);
		}

		void updateCascades(const glm::vec3& cameraPos, const glm::vec3& coverageCenter)
		{
			if (!flaxDDGIResources.isInitialized()) return;

			const uint32_t cascadeCount = flaxDDGIResources.getCascadeCount();
			if (cascadeCount == 0) return;

			// Init counters on first call
			if (flaxCascadeFrameCounters.size() < cascadeCount)
				flaxCascadeFrameCounters.assign(cascadeCount, 0u);

			// Detect camera movement for snapping.
			// Threshold: half the smallest cascade's probe spacing.
			const float moveDist = glm::length(cameraPos - flaxLastCameraPosition);
			const auto& ppc = flaxDDGIResources.getProbesPerCascade();
			float snapThreshold = 0.0f;
			if (!ppc.empty()) {
				// Use half the first (inner) cascade's spacing as snap threshold
				const DDGIConfig& config = ddgiConfig;
				snapThreshold = config.probeSpacing * 0.5f;
			}
			const bool cameraMoved = moveDist > snapThreshold;

			if (cameraMoved)
				flaxCascadesNeedUpdate = true;

			// Increment per-cascade frame counters; each cascade updates at its own frequency
			for (uint32_t c = 0; c < cascadeCount; ++c)
			{
				flaxCascadeFrameCounters[c]++;
			}

			const bool historyInvalidated = FlaxDDGIResources::computeCascades(
				ddgiConfig, cameraPos, coverageCenter, ppc, flaxDDGICascades);
			if (historyInvalidated && flaxDDGIPass != nullptr)
			{
				flaxDDGIPass->requestRuntimeReset();
			}

			flaxLastCameraPosition = cameraPos;
		}

		void releasePasses()
		{
			flaxDDGIPass.reset();
			globalSDFPass.reset();
			sharcResolvePass.reset();
			sharcUpdatePass.reset();
		}
	};
}
