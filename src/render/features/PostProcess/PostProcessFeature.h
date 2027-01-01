#pragma once
#include "../../resources/ArgumentTableOwner.h"

#include "../../graph/PassExecutor.h"
#include "../../renderer/RenderTypes.h"
#include "BloomPrefilterPass.h"
#include "BloomDownsamplePass.h"
#include "FinalColorPass.h"
#include <memory>
#include <vector>

namespace demo
{
	struct PostProcessFeature
	{
        void setCompositeSchedule(const IntroFrameSchedule& intro) { finalColorPass->setFrameInputs(&intro); }
        void clearCompositeInputs()
        {
            if (bloomPrefilterPass) bloomPrefilterPass->setBindings({});
            if (bloomDownsamplePass) bloomDownsamplePass->setBindings({});
            if (finalColorPass) finalColorPass->setBindings({});
        }
        bool ownsBloomResources() const { return bloomPrefilterPass || bloomDownsamplePass || !bloomStepInputArgumentTables.empty(); }

		void createPasses()
		{
			createBloom();
			finalColorPass = std::make_unique<FinalColorPass>();
		}

		void bindFrame(class SceneTargetAccess& device, uint32_t frameIndex, const PostProcessTemporalView& temporal,
		               rhi::ArgumentTableHandle opaque, rhi::ArgumentTableHandle lighting);

		PostProcessTargets postProcessTargets{};
		std::vector<rhi::ArgumentTableHandle> bloomPrefilterArgumentTables;
		std::vector<std::array<rhi::ArgumentTableHandle, 4>> bloomStepInputArgumentTables;
		rhi::ArgumentLayoutHandle finalColorInputArgumentLayout{};
		std::vector<rhi::ArgumentTableHandle> finalColorInputArgumentTables;
		std::array<rhi::ArgumentLayoutHandle, 2> finalColorPipelineArgumentLayouts{};
		PipelineHandle bloomPrefilterPipeline{};
		PipelineHandle bloomDownsamplePipeline{};
		PipelineHandle bloomUpsamplePipeline{};
		PipelineHandle finalColorPipeline{};
#ifdef MGIP_DIRECT_PRESENT
		PipelineHandle directColorPipeline{};
		rhi::TextureFormat directColorFormat{rhi::TextureFormat::undefined};
#endif
		std::unique_ptr<BloomPrefilterPass> bloomPrefilterPass;
		std::unique_ptr<BloomDownsamplePass> bloomDownsamplePass;
		std::unique_ptr<FinalColorPass> finalColorPass;

		bool bloomEnabled{true};

		void createBloom()
		{
			if (!bloomEnabled) return;
			bloomPrefilterPass = std::make_unique<BloomPrefilterPass>();
			bloomDownsamplePass = std::make_unique<BloomDownsamplePass>();
		}

		void scheduleBloom(PassExecutor& graph) const
		{
			if (!bloomEnabled) return;
			graph.addPass(*bloomPrefilterPass);
			graph.addPass(*bloomDownsamplePass);
		}

		void scheduleComposite(PassExecutor& graph) const
		{
			graph.addPass(*finalColorPass);
		}

		void bindTemporal(const PostProcessTemporalView& temporal)
		{
			if (bloomPrefilterPass != nullptr)
			{
				bloomPrefilterPass->setTemporalView(temporal);
			}
			if (bloomDownsamplePass != nullptr)
			{
				bloomDownsamplePass->setTemporalView(temporal);
			}
			if (finalColorPass != nullptr)
			{
				finalColorPass->setTemporalView(temporal);
			}
		}

		void buildComposite(const auto& create, rhi::TextureFormat bloom, rhi::TextureFormat output)
		{
			if (bloomEnabled) bloomPrefilterPipeline = create("fragmentBloomPrefilterMain", bloom, false, 0x6104u);
			if (bloomEnabled) bloomDownsamplePipeline = create("fragmentBloomDownsampleMain", bloom, false, 0x6105u);
			finalColorPipeline = create("fragmentFinalColorMain", output, false, 0x6106u);
			if (bloomEnabled) bloomUpsamplePipeline = create("fragmentBloomUpsampleMain", bloom, false, 0x6108u);
		}

		void releaseComposite()
		{
			if (bloomPrefilterPass) bloomPrefilterPass->setBindings({});
			if (bloomDownsamplePass) bloomDownsamplePass->setBindings({});
			if (finalColorPass) finalColorPass->setBindings({});
			bloomPrefilterPipeline = {};
			bloomDownsamplePipeline = {};
			bloomUpsamplePipeline = {};
			finalColorPipeline = {};
#ifdef MGIP_DIRECT_PRESENT
			directColorPipeline = {};
			directColorFormat = rhi::TextureFormat::undefined;
#endif
		}

		ArgumentTableOwner bindings;
		void allocateInputs(rhi::Device& device, rhi::ArgumentLayoutHandle layout, uint32_t count)
		{
			if (!bloomEnabled) return;
			bloomPrefilterArgumentTables.resize(count);
			bloomStepInputArgumentTables.resize(count);
			for (uint32_t i = 0; i < count; ++i)
			{
				bloomPrefilterArgumentTables[i] = bindings.persistent(device, layout, "gpu-driven-lighting-bloom-prefilter-input");
				for (auto& table : bloomStepInputArgumentTables[i])
					table = bindings.persistent(device, layout, "gpu-driven-bloom-step-input");
			}
		}

		void releasePasses()
		{
			finalColorPass.reset();
			bloomDownsamplePass.reset();
			bloomPrefilterPass.reset();
		}
	};
}
