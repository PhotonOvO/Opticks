#pragma once

#include "LightingResources.h"
#include "LightResources.h"
#include "IBLResources.h"
#include "../../resources/ArgumentTableOwner.h"
#include "../../graph/PassExecutor.h"
#include "../../renderer/RenderTypes.h"
#include "ClusteredLightCullingPass.h"
#include "LightPass.h"
#include "SkyboxPass.h"
#include <memory>
#include <vector>

namespace demo
{
	struct LightingFeature
	{
        void clearClusterInputs() { if (clusteredLightCullingPass) clusteredLightCullingPass->setBindings({}); }

		void createPasses(LightPass::Bindings lightPassBindings,
		                  SkyboxPass::Bindings skyboxPassBindings)
		{
			clusteredLightCullingPass = std::make_unique<ClusteredLightCullingPass>();
			lightPass = std::make_unique<LightPass>(std::move(lightPassBindings));
			skyboxPass = std::make_unique<SkyboxPass>(std::move(skyboxPassBindings));
		}

		void bindShading()
		{
			if (lightPass != nullptr)
			{
				lightPass->setBindings(LightPass::Bindings{
					.lightPipeline = lightHdrPipeline,
					.productionPipeline = productionPipeline,
				});
			}
			if (skyboxPass != nullptr)
			{
				skyboxPass->setBindings(SkyboxPass::Bindings{
					.skyboxPipeline = skyboxPipeline,
				});
			}
		}

		[[nodiscard]] std::array<PassExecutor::BufferBinding, 9> frameBuffers(uint32_t slot)
		{
			return {{
				{.handle = kPassPointLightBufferHandle, .rhiBuffer = sceneLightResources.getPointLightBuffer(slot)},
				{.handle = kPassSpotLightBufferHandle, .rhiBuffer = sceneLightResources.getSpotLightBuffer(slot)},
				{.handle = kPassPointLightCoarseBoundsHandle, .rhiBuffer = sceneLightResources.getPointCoarseBoundsBuffer(slot)},
				{.handle = kPassSpotLightCoarseBoundsHandle, .rhiBuffer = sceneLightResources.getSpotCoarseBoundsBuffer(slot)},
				{.handle = kPassLightCoarseCullingUniformHandle, .rhiBuffer = sceneLightResources.getCoarseCullingUniformBuffer(slot)},
				{.handle = kPassClusteredLightUniformHandle, .rhiBuffer = lightResources.getClusteredUniformBuffer(slot)},
				{.handle = kPassClusterLightCountsHandle, .rhiBuffer = lightResources.getClusterCountsBuffer(slot)},
				{.handle = kPassClusterLightIndicesHandle, .rhiBuffer = lightResources.getClusterIndicesBuffer(slot)},
				{.handle = kPassClusterLightStatsHandle, .rhiBuffer = lightResources.getClusterStatsBuffer(slot)},
			}};
		}

		ArgumentTableOwner lightingBindings;
		LightResources sceneLightResources{};
		LightingResources lightResources;
		rhi::ArgumentLayoutHandle lightingArgumentLayout{};
		rhi::ArgumentLayoutHandle lightingSceneArgumentLayout{};
		rhi::ArgumentLayoutHandle lightCoarseCullingArgumentLayout{};
		std::vector<rhi::BufferHandle> lightCoarseCullingBufferHandles;
		std::vector<rhi::BufferHandle> lightingInputBufferHandles;
		std::vector<rhi::ArgumentTableHandle> lightCoarseCullingArgumentTables;
		std::vector<rhi::ArgumentTableHandle> lightingSceneArgumentTables;
		std::vector<rhi::ArgumentTableHandle> lightingInputArgumentTables;
		std::vector<rhi::ArgumentTableHandle> lightOpaqueInputArgumentTables;
		rhi::SamplerHandle iblCubeSamplerHandle{};
		rhi::SamplerHandle iblLutSamplerHandle{};
		std::array<rhi::ArgumentLayoutHandle, 2> lightPipelineArgumentLayouts{};
		PipelineHandle lightHdrPipeline{};
		PipelineHandle productionPipeline{};
		static constexpr uint32_t productionVariant = 0x6110u;
		PipelineHandle skyboxPipeline{};
		PipelineHandle clusteredLightCullingPipeline{};
		std::vector<shaderio::LightData> pointLights;
		std::vector<shaderio::LightData> spotLights;
#ifdef HMOBILE_CINEMATIC
        std::array<rhi::TextureHandle,3> bistroImages{};
        std::array<rhi::TextureViewHandle,3> bistroViews{};
#endif
        rhi::TextureHandle localProbeImage{};
        rhi::TextureViewHandle localProbeView{};
        uint32_t localProbeMips{};
        rhi::TextureHandle iblEnvironmentImage{};
		rhi::TextureViewHandle iblEnvironmentView{};
		IBLResources iblResources{};
		rhi::TextureFormat iblEnvironmentFormat{rhi::TextureFormat::undefined};
		rhi::Extent2D iblEnvironmentExtent{};
		uint32_t iblEnvironmentMipCount{0};
		uint64_t iblEnvironmentEstimatedBytes{0};
		bool iblEnvironmentLoaded{false};
		bool iblUsingFallback{true};
		bool cachedIBLEnvironmentEnabled{false};
		std::string iblEnvironmentPath;
		std::string iblEnvironmentStatus{"Not initialized"};
		std::unique_ptr<ClusteredLightCullingPass> clusteredLightCullingPass;
		std::unique_ptr<LightPass> lightPass;
		std::unique_ptr<SkyboxPass> skyboxPass;

		void scheduleClusters(PassExecutor& graph) const
		{
			graph.addPass(*clusteredLightCullingPass);
		}

		const LocalReadPhase& localRead() const { return *lightPass; }

		void scheduleLighting(PassExecutor& graph) const
		{
			graph.addPass(*lightPass);
			scheduleSky(graph);
		}

		void scheduleSky(PassExecutor& graph) const
		{
			graph.addPass(*skyboxPass);
		}

		void bindClusters(uint32_t frameIndex)
		{
			if (clusteredLightCullingPass == nullptr)
			{
				return;
			}
			clusteredLightCullingPass->setBindings(ClusteredLightCullingPass::Bindings{
				.pipeline = clusteredLightCullingPipeline,
				.coarseCullingArgumentTable = frameIndex < lightCoarseCullingArgumentTables.size()
					? lightCoarseCullingArgumentTables[frameIndex] : rhi::ArgumentTableHandle{},
				.clusterStatsBuffer = lightResources.getClusterStatsBuffer(frameIndex),
				.clusterStatsReadbackBuffer = lightResources.getClusterStatsReadbackBuffer(frameIndex),
			});
		}

		void buildLighting(const auto& create, rhi::TextureFormat hdr)
		{
			lightHdrPipeline = create("fragmentHdrMain", hdr, false, 0x6101u);
#ifdef HMOBILE_APPLE_TILE
			productionPipeline = create("fragmentHdrMain", hdr, false, productionVariant);
#endif
			skyboxPipeline = create("fragmentSkyboxMain", hdr, true, 0x6102u);
		}

		void releaseLighting(rhi::Device* device)
		{
			if (clusteredLightCullingPass) clusteredLightCullingPass->setBindings({});
			if (lightPass) lightPass->setBindings({});
			if (skyboxPass) skyboxPass->setBindings({});
			if (device && !clusteredLightCullingPipeline.isNull())
				device->destroyPipeline(clusteredLightCullingPipeline);
			clusteredLightCullingPipeline = {};
			productionPipeline = {};
			lightHdrPipeline = {};
			skyboxPipeline = {};
		}

		void releasePasses()
		{
			skyboxPass.reset();
			lightPass.reset();
			clusteredLightCullingPass.reset();
		}
	};
}
