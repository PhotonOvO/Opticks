#pragma once
#include "../../resources/PersistentRenderTargets.h"

#include "CSMShadowResources.h"
#include "../../graph/PassExecutor.h"
#include "../../renderer/RenderTypes.h"
#include "../../pipelines/RendererPipelines.h"
#include "CSMShadowPass.h"
#include "ShadowAtlasPass.h"
#include <memory>
#include <vector>

namespace demo
{
	class FrameSubmission;
	class LightUniforms;
	class RasterTables;
	struct ShadowInputs
	{
		FrameSubmission& submission;
		LightUniforms& lighting;
		RasterTables& tables;
	};
	struct ShadowFeature
	{
        void setShadowInputs(const VisibilityFrameData& frame, const FeatureSchedule& schedule)
        {
            csmShadowPass->setFrameInputs(&frame, &schedule);
            shadowAtlasPass->setFrameInputs(&schedule);
        }

		void createPasses(ShadowAtlasPass::Bindings shadowAtlasPassBindings)
		{
			csmShadowPass = std::make_unique<CSMShadowPass>();
			shadowAtlasPass = std::make_unique<ShadowAtlasPass>(std::move(shadowAtlasPassBindings));
		}

		void bindCascades(const CSMShadowPassView& view)
		{
			if (csmShadowPass) csmShadowPass->setBindings(view);
		}

		void initCSMShadowResources(ShadowInputs);
		void shutdownCSMShadowResources(ShadowInputs);
		void publishShadowLightingSnapshot(ShadowInputs) noexcept;
		void updateCascades(ShadowInputs, const RenderParams&, const shaderio::CameraUniforms&, glm::vec3, glm::vec3, bool);
		[[nodiscard]] shaderio::ShadowCullPushConstants buildShadowCullPushConstants(uint32_t, uint32_t) const;

		ShadowTargets targets{};
		PipelineResources pipelines;
		CSMShadowResources csmShadowResources{};
		std::array<rhi::TextureViewHandle, shaderio::LCascadeCount> csmCascadeViewHandles{};
		rhi::TextureViewHandle csmCascadeArrayViewHandle{};
		rhi::BufferHandle shadowPackedVertexBufferRHI{};
		rhi::BufferHandle shadowPackedIndexBufferRHI{};
		rhi::SamplerHandle shadowPointClampSamplerHandle{};
#ifdef MGIP_SHADOW_GATHER_COMPARE
		rhi::SamplerHandle shadowComparisonSampler{};
#endif
		uint32_t shadowAtlasTileSize{512u};
		uint32_t shadowAtlasAllocatedTiles{0};
		uint64_t shadowContentVersion{1};
		std::unique_ptr<CSMShadowPass> csmShadowPass;
		std::unique_ptr<ShadowAtlasPass> shadowAtlasPass;

		void bindCasters(ShadowCasterInputs casters) noexcept
		{
			if (csmShadowPass) csmShadowPass->setCasters(casters);
			if (shadowAtlasPass) shadowAtlasPass->setCasters(casters);
		}

		void schedule(PassExecutor& graph) const
		{
			graph.addPass(*csmShadowPass);
			graph.addPass(*shadowAtlasPass);
		}

		void bindAtlas(rhi::ArgumentTableHandle table, RTSubstituteCounters& counters)
		{
			if (shadowAtlasPass == nullptr)
			{
				return;
			}
			shadowAtlasPass->setView(ShadowAtlasPassView{
				.csmResources = &csmShadowResources,
				.atlasImage = targets.shadowAtlasImage,
				.atlasView = targets.shadowAtlasView,
				.atlasExtent = targets.shadowAtlasExtent,
				.tileSize = shadowAtlasTileSize,
				.shadowPipeline = pipelines.getCSMShadowPipelineHandle(),
				.drawArgumentTable = table,
				.shadowPackedVertexBuffer = shadowPackedVertexBufferRHI,
				.shadowPackedIndexBuffer = shadowPackedIndexBufferRHI,
				.substituteCounters = &counters,
			});
		}

		void buildCulling(rhi::Device& device, rhi::ArgumentLayoutHandle layout)
		{
			buildShadowCullingPipeline(device, layout, pipelines);
		}

		void releasePasses()
		{
			shadowAtlasPass.reset();
			csmShadowPass.reset();
		}

		void build(rhi::Device& device, const RasterPipelineInputs& inputs)
		{
			setRasterLayouts(inputs, pipelines);
			buildShadowPipelines(device, inputs, pipelines);
		}
	};
}
