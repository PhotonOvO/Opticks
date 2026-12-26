#pragma once
#include "../../resources/PersistentRenderTargets.h"

#include "../../pipelines/RTPipeline.h"
#include "../../pipelines/IntroHybridPipeline.h"
#include "../../diagnostics/RTHybridTelemetry.h"
#include "../../raytracing/RTSubstituteCounters.h"
#include "../../raytracing/RayScheduler.h"
#include "StochasticDirectLightFeature.h"
#include "../../graph/PassExecutor.h"
#include "../../renderer/RenderTypes.h"
#include "RTGITracePass.h"
#include <memory>
#include <functional>
#include "../../../rhi/RHIQueue.h"
#include <vector>

namespace demo
{
	struct FramePolicy
	{
        // Product-provided ray lighting owns its own scheduling and history.
        bool externalRayLighting{};
        std::function<rhi::QueryPoolHandle(uint32_t)> graphTimer;
        std::function<void(rhi::Queue&, rhi::SubmissionToken)> onSubmission;
		HybridRTTargets targets{};
		FeatureSchedule rtSchedule{};
		IntroFrameSchedule introSchedule{};
		bool referenceDebugGuides{};
		uint32_t rtScheduleLoggedState{0xFFFFFFFFu};
		RTHybridTelemetry hybridTelemetry{};
		RTSubstituteCounters substituteCounters{};
		RayScheduler rayScheduler{};
	};

	struct HybridRTFeature
	{
		void createPasses(RTGITracePass::Bindings rtgiTracePassBindings)
		{
			rtgiTracePass = std::make_unique<RTGITracePass>(std::move(rtgiTracePassBindings));
			stochasticDirectLightPass = std::make_unique<StochasticDirectLightPass>(stochasticDirectLightFeature, directInputs);
			rtaoPass = std::make_unique<RTAOPass>(stochasticDirectLightFeature, directInputs);
		}

		void bindRtgiTracePass(RTGITraceView view)
		{
			view.rtgiPipeline = rtgiPipeline;
			view.rtReflectionPipeline = rtReflectionPipeline;
			view.introIndirectPipeline = introIndirectPipeline;
			rtgiTracePass->setView(view);
		}

		void requireFrameCapacity(uint32_t) const;
		void buildTracePipelines(rhi::Device&);
		void releaseTracePipelines(rhi::Device&);
		StochasticDirectLightFeature stochasticDirectLightFeature{};
		DirectLightingInputs directInputs{};
		rhi::ArgumentLayoutHandle rtgiSrvLayout{};
		rhi::ArgumentLayoutHandle rtgiUavLayout{};
		rhi::ArgumentLayoutHandle rtgiSamplerLayout{};
		rhi::ArgumentLayoutHandle rtgiCbvLayout{};
		rhi::ArgumentTableHandle rtgiSrvTables[3][2]{};
		rhi::ArgumentTableHandle rtgiUavTables[3][2]{};
		rhi::ArgumentTableHandle rtgiSamplerTables[3][2]{};
		rhi::ArgumentTableHandle rtgiCbvTables[3][2]{};
		PipelineHandle rtgiPipeline{};
		PipelineHandle rtReflectionPipeline{};
		PipelineHandle introIndirectPipeline{};
		std::unique_ptr<RTGITracePass> rtgiTracePass;
		std::unique_ptr<StochasticDirectLightPass> stochasticDirectLightPass;
		std::unique_ptr<RTAOPass> rtaoPass;

		void scheduleDirect(PassExecutor& graph) const
		{
			graph.addPass(*stochasticDirectLightPass);
			graph.addPass(*rtaoPass);
		}

		void scheduleTrace(PassExecutor& graph) const
		{
			graph.addPass(*rtgiTracePass);
		}

		void releasePasses()
		{
			rtaoPass.reset();
			stochasticDirectLightPass.reset();
			rtgiTracePass.reset();
		}
	};
}
