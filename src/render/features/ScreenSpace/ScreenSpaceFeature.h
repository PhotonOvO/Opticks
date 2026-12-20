#pragma once
#include "../../resources/PersistentRenderTargets.h"

#include "../../resources/ArgumentTableOwner.h"
#include "../../graph/PassExecutor.h"
#include "../../renderer/RenderTypes.h"
#include "AOPass.h"
#include "SSRPass.h"
#include <memory>
#include <vector>

namespace demo
{
	class FrameSubmission;
	class SceneTargetAccess;
	class RasterDeviceState;
	struct ScreenSpaceInputs
	{
		FrameSubmission& submission;
		SceneTargetAccess& targets;
		RasterDeviceState& state;
	};
	class HiZDepthPyramid;

	struct ScreenSpaceFeature
	{
		void resolveOptions(DebugPassOptions& options) const noexcept
		{
			const auto features = targets.selected;
			options.enableAO &= features.gtao;
			options.enableSSR &= features.ssr;
		}
		void bindOutputs(PassExecutor&) const;
		void initialize(rhi::Device&, uint32_t frameCount);
		void shutdown(rhi::Device*);
		void buildPipelines(rhi::Device&);
		void releasePipelines(rhi::Device&);
		void createPasses(ScreenSpaceInputs, const RenderFrameTargets&, const HiZDepthPyramid&);
		void createGtao();
		void updateGtao(rhi::Device&, uint32_t, rhi::TextureViewHandle depth, rhi::TextureViewHandle normals);
		void update(ScreenSpaceInputs, const RenderFrameTargets&, uint32_t);
		rhi::ArgumentTableHandle traceTable(ScreenSpaceInputs, const RenderFrameTargets&,
		                                  const HiZDepthPyramid&, rhi::BufferHandle, uint32_t);
		ScreenSpaceTargets targets{};
		struct SsrTempArgumentTable
		{
			rhi::ArgumentTableHandle table{};
			std::array<rhi::TextureViewHandle, shaderio::LDepthPyramidMaxMips> pyramid{};
			rhi::TextureViewHandle historyView{};
			rhi::TextureViewHandle depthView{};
			rhi::TextureViewHandle gbufferView0{};
			rhi::TextureViewHandle gbufferView1{};
			rhi::TextureViewHandle rawView{};
			rhi::BufferHandle cameraBuffer{};
			uint32_t cameraOffset{0};
		};
		ArgumentTableOwner screenBindings;
		rhi::ArgumentLayoutHandle aoArgumentLayout{};
		PipelineHandle gtaoPipelineHandle{};
		PipelineHandle aoDenoisePipelineHandle{};
		PipelineHandle ssrTracePipelineHandle{};
		PipelineHandle ssrDenoisePipelineHandle{};
		rhi::ArgumentLayoutHandle ssrLayoutHandle{};
		std::vector<rhi::ArgumentTableHandle> aoArgumentTables;
		std::vector<rhi::ArgumentTableHandle> aoDenoiseArgumentTables;
		std::vector<rhi::ArgumentTableHandle> ssrDenoiseArgumentTables;
		std::vector<SsrTempArgumentTable> ssrTempArgumentTables;
		std::unique_ptr<AOPass> aoPass;
		std::unique_ptr<SSRPass> ssrPass;

		bool gtaoReady() const
		{
			return !targets.aoDenoisedView.isNull() && !gtaoPipelineHandle.isNull() && !aoDenoisePipelineHandle.isNull();
		}
		bool ssrReady() const
		{
			return !targets.ssrRawView.isNull() && !targets.ssrDenoisedView.isNull() &&
			       !ssrTracePipelineHandle.isNull() && !ssrDenoisePipelineHandle.isNull();
		}
		void scheduleGtao(PassExecutor& graph) const
		{
			if (aoPass) graph.addPass(*aoPass);
		}
		void scheduleSsr(PassExecutor& graph) const
		{
			if (ssrPass) graph.addPass(*ssrPass);
		}

		void bind(uint32_t frameIndex, RTSubstituteCounters& counters, const FeatureSchedule& policy)
		{
			if (aoPass) aoPass->setFrameInputs(&policy);
			if (ssrPass) ssrPass->setFrameInputs(&policy);
			const auto table = [frameIndex](const auto& tables) {
				return frameIndex < tables.size() ? tables[frameIndex] : rhi::ArgumentTableHandle{};
			};
			const rhi::Extent2D halfExtent = targets.indirectLightingLifecycleHalfExtent;
			if (aoPass != nullptr)
			{
				aoPass->setBindings(ScreenSpaceEffectView{
					.halfExtent = halfExtent,
					.rawImage = targets.aoRawImage,
					.denoisedImage = targets.aoDenoisedImage,
					.tracePipeline = gtaoPipelineHandle,
					.denoisePipeline = aoDenoisePipelineHandle,
					.traceArgumentTable = table(aoArgumentTables),
					.denoiseArgumentTable = table(aoDenoiseArgumentTables),
					.substituteCounters = &counters,
				});
			}
			if (ssrPass != nullptr)
			{
				ssrPass->setEffectView(ScreenSpaceEffectView{
					.halfExtent = halfExtent,
					.rawImage = targets.ssrRawImage,
					.denoisedImage = targets.ssrDenoisedImage,
					.tracePipeline = ssrTracePipelineHandle,
					.denoisePipeline = ssrDenoisePipelineHandle,
					.traceArgumentTable = {},
					.denoiseArgumentTable = table(ssrDenoiseArgumentTables),
					.substituteCounters = &counters,
				});
			}
		}

		void releasePasses()
		{
			ssrPass.reset();
			aoPass.reset();
		}
	};
}
