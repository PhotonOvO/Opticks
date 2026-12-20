#pragma once
#include "WorldDebugDraw.h"
#include "PTDebugQuadPass.h"

#include "../../graph/PassExecutor.h"
#include "../../renderer/RenderTypes.h"
#include "../../pipelines/RendererPipelines.h"
#include "DDGIDebugPass.h"
#include <memory>
#include <vector>

namespace demo
{
	struct DebugDrawFeature
	{
        bool hasProbeDebug() const { return bool(ddgiDebugPass); }
        void setDebugSchedule(const FeatureSchedule& schedule) { ddgiDebugPass->setFrameInputs(&schedule); }

		void createPasses(DDGIDebugPass::Bindings ddgiDebugPassBindings)
		{
			ddgiDebugPass = std::make_unique<DDGIDebugPass>(std::move(ddgiDebugPassBindings));
		}

		void bindDdgiDebugInputs(DDGIDebugDataView view)
		{
			ddgiDebugPass->setDataView(view);
		}

		PTDebugQuadPass debugQuad;
		void scheduleQuad(PassExecutor& graph) { graph.addPass(debugQuad); }

		PipelineResources pipelines;
		std::unique_ptr<DDGIDebugPass> ddgiDebugPass;

		void schedule(PassExecutor& graph) const
		{
			graph.addPass(*ddgiDebugPass);
		}

		void releasePasses()
		{
			ddgiDebugPass.reset();
		}

		void build(rhi::Device& device, const RasterPipelineInputs& inputs)
		{
			setRasterLayouts(inputs, pipelines);
			buildDebugPipelines(device, inputs, pipelines);
		}
	};
}
