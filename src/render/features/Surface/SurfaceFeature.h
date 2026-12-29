#pragma once

#include "../../resources/HiZDepthPyramid.h"
#include "../../graph/PassExecutor.h"
#include "../../renderer/RenderTypes.h"
#include "../../pipelines/RendererPipelines.h"
#include "DepthPrepass.h"
#include "DepthPyramidPass.h"
#include "GBufferPass.h"
#include "SurfaceHistoryCapturePass.h"
#include "VelocityPass.h"
#include "ForwardPass.h"
#include <memory>
#include <vector>

namespace demo
{
	struct SurfaceFeature
	{
        bool tvb2Enabled{};
        bool frontierVisibilityEnabled{};
        bool frontierHardwareSurface{};
        bool frontierStableRaster{};
        void setVisibilityInputs(const VisibilityFrameData& frame)
        {
            depthPrepass->setFrameInputs(&frame);
            depthPyramidPass->setFrameInputs(&frame);
            forwardPass->setFrameInputs(&frame);
            gbufferPass->setFrameInputs(&frame);
        }

		void createHistoryCapture(TemporalSurfaceHistory& history)
		{
			surfaceHistoryCapturePass = std::make_unique<SurfaceHistoryCapturePass>(&history);
		}

		void createPasses(DepthPrepass::Bindings depthPrepassBindings,
		                  DepthPyramidPass::Bindings depthPyramidPassBindings,
		                  GBufferPass::Bindings gbufferPassBindings,
		                  ForwardPass::Bindings forwardPassBindings,
		                  VelocityPass::Bindings velocityPassBindings)
		{
			depthPrepass = std::make_unique<DepthPrepass>(std::move(depthPrepassBindings));
			depthPyramidPass = std::make_unique<DepthPyramidPass>(std::move(depthPyramidPassBindings));
			gbufferPass = std::make_unique<GBufferPass>(std::move(gbufferPassBindings));
			forwardPass = std::make_unique<ForwardPass>(std::move(forwardPassBindings));
			velocityPass = std::make_unique<VelocityPass>(std::move(velocityPassBindings));
		}

		void bindDepth(const DepthPrepassView& view)
		{
			if (depthPrepass) depthPrepass->setView(view);
		}
		void bindGBuffer(const GBufferPassView& view)
		{
			if (gbufferPass) gbufferPass->setView(view);
		}
		void bindForward(const ForwardDrawView& view)
		{
			if (forwardPass) forwardPass->setDrawView(view);
		}

		void bindVelocity(rhi::Device* device)
		{
			if (velocityPass != nullptr)
			{
				velocityPass->setBindings(VelocityPass::Bindings{
					.device = device,
					.velocityPipeline = velocityPipeline,
				});
			}
		}

		PipelineResources pipelines;
		HiZDepthPyramid hiZDepthPyramid;
		PipelineHandle velocityPipeline{};
		std::unique_ptr<DepthPrepass> depthPrepass;
		std::unique_ptr<DepthPyramidPass> depthPyramidPass;
		std::unique_ptr<GBufferPass> gbufferPass;
		std::unique_ptr<SurfaceHistoryCapturePass> surfaceHistoryCapturePass;
		std::unique_ptr<VelocityPass> velocityPass;
		std::unique_ptr<ForwardPass> forwardPass;

		void scheduleDepth(PassExecutor& graph) const
		{
			graph.addPass(*depthPrepass);
			graph.addPass(*depthPyramidPass);
		}

		const LocalSurfacePhase& localSurface() const { return *gbufferPass; }

		void scheduleGBuffer(PassExecutor& graph) const
		{
			graph.addPass(*gbufferPass);
		}

		void scheduleVelocity(PassExecutor& graph) const
		{
			graph.addPass(*velocityPass);
		}

		void scheduleForward(PassExecutor& graph) const
		{
			graph.addPass(*forwardPass);
		}

		void scheduleHistoryCapture(PassExecutor& graph) const
		{
			graph.addPass(*surfaceHistoryCapturePass);
		}

		void buildVelocity(const auto& create, rhi::TextureFormat format)
		{
			velocityPipeline = create("fragmentVelocityMain", format, false, 0x6107u);
		}

		void releaseVelocity()
		{
			if (velocityPass) velocityPass->setBindings({});
			velocityPipeline = {};
		}

		void releasePasses()
		{
			forwardPass.reset();
			velocityPass.reset();
			surfaceHistoryCapturePass.reset();
			gbufferPass.reset();
			depthPyramidPass.reset();
			depthPrepass.reset();
		}

		void build(rhi::Device& device, const RasterPipelineInputs& inputs)
		{
			setRasterLayouts(inputs, pipelines);
			buildDepthPipelines(device, inputs, pipelines);
			buildGBufferPipelines(device, inputs, pipelines);
			buildForwardPipelines(device, inputs, pipelines);
		}
	};
}
