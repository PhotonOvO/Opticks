#pragma once
#include "../../resources/ArgumentTableOwner.h"
#include "../../resources/PersistentRenderTargets.h"

#include "../../frame/FrameHistory.h"
#include "../../raytracing/SignalReconstruction.h"
#include "../../graph/PassExecutor.h"
#include "../../renderer/RenderTypes.h"
#include "RTGIDenoisePass.h"
#include "TAAResolvePass.h"
#include <memory>
#include <vector>

namespace demo
{
	struct ReconstructionFeature
	{
        void clearTemporalInputs() { if (taaResolvePass) taaResolvePass->setView({}); }
        bool hasDenoiser() const { return bool(rtgiDenoisePass); }
        void setDenoiseSchedule(const FeatureSchedule& schedule) { rtgiDenoisePass->setFrameInputs(&schedule); }

		void createTemporal(TAAResolvePass::Bindings taaResolvePassBindings)
		{
			taaResolvePass = std::make_unique<TAAResolvePass>(std::move(taaResolvePassBindings));
		}

		void createDenoise()
		{
			rtgiDenoisePass = std::make_unique<RTGIDenoisePass>();
		}

		void bindRtgiDenoiseInputs(RTGIDenoiseView view)
		{
			view.signalReconstruction = &signalReconstruction;
			view.prevDepthView = history.surface.getPrevDepthView();
			view.prevNormalView = history.surface.getPrevNormalView();
			view.diffuseHistoryViews = {targets.rtgiDiffuseHistoryView[0], targets.rtgiDiffuseHistoryView[1]};
			view.diffuseHistoryImages = {targets.rtgiDiffuseHistory[0], targets.rtgiDiffuseHistory[1]};
			view.diffuseResolvedView = targets.rtgiDiffuseResolvedView;
			view.diffuseResolvedImage = targets.rtgiDiffuseResolved;
			view.reflectionHistoryViews = {targets.rtReflectionHistoryView[0], targets.rtReflectionHistoryView[1]};
			view.reflectionHistoryImages = {targets.rtReflectionHistory[0], targets.rtReflectionHistory[1]};
			view.reflectionResolvedView = targets.rtReflectionResolvedView;
			view.reflectionResolvedImage = targets.rtReflectionResolved;
			view.previous = history.frame.denoise;
			view.recorded = &history.recordedDenoise;
			rtgiDenoisePass->setView(view);
		}

		ReconstructionTargets targets{};
		std::vector<rhi::ArgumentTableHandle> taaResolveInputArgumentTables;
		PipelineHandle tAAResolvePipeline{};
		FrameHistory history;
		SignalReconstruction signalReconstruction{};
		std::unique_ptr<RTGIDenoisePass> rtgiDenoisePass;
		std::unique_ptr<TAAResolvePass> taaResolvePass;

		void scheduleDenoise(PassExecutor& graph) const
		{
			graph.addPass(*rtgiDenoisePass);
		}

		void scheduleTemporal(PassExecutor& graph) const
		{
			graph.addPass(*taaResolvePass);
		}

		void bindTemporal(rhi::Device* device, rhi::TextureHandle depth, rhi::ArgumentTableHandle table)
		{
			if (taaResolvePass != nullptr)
			{
				const glm::vec2 jitterUv = history.frame.currentTAAJitterUv;
				taaResolvePass->setView(TAAResolveView{
					.device = device,
					.sceneDepthImage = depth,
					.pipeline = tAAResolvePipeline,
					.inputArgumentTable = table,
					.currentJitterUvX = jitterUv.x,
					.currentJitterUvY = jitterUv.y,
					.taaHistoryValid = history.frame.taaHistoryValid,
					.metalFxTemporalActive = history.frame.metalFxTemporalActive,
					.metalFxHistoryValid = history.frame.metalFxHistoryValid,
				});
			}
		}

		void buildResolve(const auto& create, rhi::TextureFormat hdr)
		{
			tAAResolvePipeline = create("fragmentTAAResolveMain", hdr, false, 0x6103u);
		}

		void releaseResolve()
		{
			if (taaResolvePass) taaResolvePass->setView({});
			tAAResolvePipeline = {};
		}

		ArgumentTableOwner bindings;
		void allocateInputs(rhi::Device& device, rhi::ArgumentLayoutHandle layout, uint32_t count)
		{
			taaResolveInputArgumentTables.resize(count);
			for (auto& table : taaResolveInputArgumentTables)
				table = bindings.persistent(device, layout, "gpu-driven-taa-resolve-input");
		}

		void releasePasses()
		{
			taaResolvePass.reset();
			rtgiDenoisePass.reset();
		}
	};
}
