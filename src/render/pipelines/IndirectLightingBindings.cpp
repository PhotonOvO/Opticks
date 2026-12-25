#include "../frame/FrameOperations.h"
#include "../../core/ProfilerMarkers.h"
#include "../resources/ArgumentTables.h"
#include "../resources/UploadUtils.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <utility>

namespace demo
{
	void PipelineLifecycle::initIndirectLightingResources()
	{
		shutdownIndirectLightingResources();
		if (!m_submission.hasRHIDevice()) return;
		indirectLightingLifecycle().initialize();
		resizeIndirectLightingResources();
		m_screenSpaceFeature.bind(m_deviceState.getCurrentFrameIndexHint(), m_policy.substituteCounters, m_policy.rtSchedule);
		m_peerFrame.syncShadowAtlasPassBindings(m_deviceState.getCurrentFrameIndexHint());
	}

	void PipelineLifecycle::shutdownIndirectLightingResources()
	{
		indirectLightingLifecycle().shutdown();
		m_screenSpaceFeature.bind(m_deviceState.getCurrentFrameIndexHint(), m_policy.substituteCounters, m_policy.rtSchedule);
		m_peerFrame.syncShadowAtlasPassBindings(m_deviceState.getCurrentFrameIndexHint());
	}

	void PipelineLifecycle::resizeIndirectLightingResources()
	{
		if (!m_submission.hasRHIDevice()) return;
		if (!indirectLightingLifecycle().resize(m_peerGi.getDDGIConfig().rtgiResolutionScale, m_peerGi.isRTGIFurnaceEnabled(),
		    [this](auto fn) { m_peerScene.executeUploadCommand(std::move(fn)); })) return;
		m_screenSpaceFeature.bind(m_deviceState.getCurrentFrameIndexHint(), m_policy.substituteCounters, m_policy.rtSchedule);
		m_peerFrame.syncShadowAtlasPassBindings(m_deviceState.getCurrentFrameIndexHint());
	}

	rhi::BufferHandle IndirectLighting::getRTGIInstanceBuffer() const
	{
		return m_rays ? m_rays->scene.geometryMaterialDB.getInstanceShadingBuffer() : rhi::BufferHandle{};
	}

	rhi::BufferHandle IndirectLighting::getRTGeometryVertexArena() const
	{
		if (m_rays && !m_rays->scene.geometryMaterialDB.getVertexArena().isNull())
		{
			return m_rays->scene.geometryMaterialDB.getVertexArena();
		}
		return m_peerScene.getMeshPool().getSharedVertexBufferRHIHandle();
	}

	rhi::BufferHandle IndirectLighting::getRTGeometryIndexArena() const
	{
		if (m_rays && !m_rays->scene.geometryMaterialDB.getIndexArena().isNull())
		{
			return m_rays->scene.geometryMaterialDB.getIndexArena();
		}
		return m_peerScene.getMeshPool().getSharedIndexBufferRHIHandle();
	}

	bool IndirectLighting::isRTGIEnabled() const
	{
		// Fall back to the DDGI path when there is no usable RT pipeline/view or the
		// scene TLAS has not been built (no-RT backend, empty scene).
		return m_rays && (getDDGIConfig().rtgiEnabled || isRTGIFurnaceEnabled())
			&& !m_rays->passes.rtgiPipeline.isNull() && !m_policy.targets.rtgiDiffuseRawView.isNull()
			&& m_rays->scene.asManager.isValid();
	}

	void PipelineLifecycle::bindIndirectLightingPassResources(PassExecutor& graph)
		{
		m_screenSpaceFeature.bindOutputs(graph);
		if (!m_shadowFeature.targets.shadowAtlasImage.isNull())
		{
			graph.bindTexture({
				.handle = kPassShadowAtlasHandle,
				.rhiTexture = m_shadowFeature.targets.shadowAtlasImage,
				.aspect = rhi::TextureAspect::depth,
				.initialState = rhi::ResourceState::Undefined,
				.isSwapchain = false,

			});
		}

		const std::array<TextureHandle, 9> bloomHandles{
			kPassBloomHalfHandle,
			kPassBloomQuarterHandle,
			kPassBloomEighthHandle,
			kPassBloomSixteenthHandle,
			kPassBloomThirtySecondHandle,
			kPassBloomUpsampleSixteenthHandle,
			kPassBloomUpsampleEighthHandle,
			kPassBloomUpsampleQuarterHandle,
			kPassBloomOutputHandle,
		};
		const std::array<rhi::TextureHandle, 9> bloomImages{
			m_sceneTargets.getBloomHalfImage(),
			m_sceneTargets.getBloomQuarterImage(),
			m_sceneTargets.getBloomEighthImage(),
			m_sceneTargets.getBloomSixteenthImage(),
			m_sceneTargets.getBloomThirtySecondImage(),
			m_sceneTargets.getBloomUpsampleSixteenthImage(),
			m_sceneTargets.getBloomUpsampleEighthImage(),
			m_sceneTargets.getBloomUpsampleQuarterImage(),
			m_sceneTargets.getBloomOutputImage(),
		};
		static_assert(std::tuple_size_v<decltype(bloomHandles)> == std::tuple_size_v<decltype(bloomImages)>);
		for (size_t bloomIndex = 0; bloomIndex < bloomHandles.size(); ++bloomIndex)
		{
			m_reconstructionFeature.history.bloomResourceStates[bloomIndex].track(bloomImages[bloomIndex]);
			graph.bindTexture({
				.handle = bloomHandles[bloomIndex],
				.rhiTexture = bloomImages[bloomIndex],
				.aspect = rhi::TextureAspect::color,
				.initialState = m_reconstructionFeature.history.bloomResourceStates[bloomIndex].state,
				.isSwapchain = false,
			});
		}
	}

	void PipelineLifecycle::initIndirectLightingPipelines()
	{
		shutdownIndirectLightingPipelines();
		indirectLightingLifecycle().buildPipelines();
		m_screenSpaceFeature.bind(m_deviceState.getCurrentFrameIndexHint(), m_policy.substituteCounters, m_policy.rtSchedule);
	}

	void PipelineLifecycle::shutdownIndirectLightingPipelines()
	{
		indirectLightingLifecycle().releasePipelines();
		m_screenSpaceFeature.bind(m_deviceState.getCurrentFrameIndexHint(), m_policy.substituteCounters, m_policy.rtSchedule);
	}

	void PipelineLifecycle::updateIndirectLightingDescriptors(uint32_t frameIndex)
	{
#ifdef HMOBILE_APPLE_TILE
		// No screen-space passes or RT surface-history capture in this graph.
		// The memoryless MRTs cannot be placed in sampled argument tables.
		(void)frameIndex;
		return;
#endif
		if (m_data.m_frameTargets.surface.sceneDepthView.isNull() || m_data.m_frameTargets.surface.gbufferViews[1].isNull())
		{
			if (m_screenSpaceFeature.targets.selected.any())
				throw std::logic_error("Missing depth or normal producer for selected screen effects");
			return;
		}
		m_screenSpaceFeature.update({m_submission, m_sceneTargets, m_deviceState}, m_data.m_frameTargets, frameIndex);
		if (m_data.m_useHybridGraph) m_reconstructionFeature.history.surface.updateDescriptors(
			frameIndex, m_data.m_frameTargets.surface.sceneDepthView, m_data.m_frameTargets.surface.gbufferViews[1]);
	}

	IndirectLighting::RTGITraceTables IndirectLighting::acquireRTGITraceArgumentTables(
		uint32_t frameIndex,
		uint32_t passVariantIndex,
		rhi::TextureViewHandle environmentView,
		rhi::TextureViewHandle gbufferPackedView,
		rhi::TextureViewHandle sceneDepthView,
		rhi::BufferHandle instanceShadingBuffer,
		rhi::TextureViewHandle gbuffer0View,
		rhi::BufferHandle vertexArenaBuffer,
		rhi::BufferHandle indexArenaBuffer,
		rhi::BufferHandle pointLightBuffer,
		rhi::BufferHandle spotLightBuffer,
		rhi::TextureViewHandle prevHDRView,
		rhi::AccelerationStructureHandle tlas,
		rhi::TextureViewHandle prevDepthView,
		rhi::BufferHandle materialBuffer,
		rhi::BufferHandle activeReflectionTilesBuffer,
		rhi::BufferHandle radianceCacheReadBuffer,
		rhi::BufferHandle radianceCacheWriteBuffer,
		rhi::BufferHandle sharcHashEntriesBuffer,
		std::span<const rhi::TextureViewHandle> bindlessMaterialTextures,
		rhi::TextureViewHandle outputView,
		rhi::TextureViewHandle specularOutputView,
		rhi::SamplerHandle linearSampler,
		rhi::BufferHandle cbvBuffer,
		uint64_t cbvOffset,
		uint64_t cbvSize)
	{
		RTGITraceTables result{};
		if (!m_rays || m_rays->passes.rtgiSrvLayout.isNull() || m_rays->passes.rtgiUavLayout.isNull() || m_rays->passes.rtgiSamplerLayout.isNull()
			|| m_rays->passes.rtgiCbvLayout.isNull() || tlas.isNull() || outputView.isNull()
			|| specularOutputView.isNull()
			|| linearSampler.isNull() || cbvBuffer.isNull()
			// u2 is the telemetry block; without it the table would be invalid and the kernels
			// would read a stale descriptor. Telemetry is created at the frame boundary, so this
			// only trips if its creation failed.
			|| m_policy.hybridTelemetry.getCounterBuffer().isNull())
		{
			return result;
		}
		std::vector<rhi::ArgumentWrite> srvWrites;
		srvWrites.reserve(13u + bindlessMaterialTextures.size());
		const auto addTex = [&](uint32_t reg, rhi::TextureViewHandle v)
		{
			if (!v.isNull())
			{
				srvWrites.push_back(rhi::ArgumentWrite{
					.binding = reg, .type = rhi::ArgumentType::sampledTexture, .textureView = v});
			}
		};
		const auto addBuf = [&](uint32_t reg, rhi::BufferHandle b)
		{
			if (!b.isNull())
			{
				srvWrites.push_back(rhi::ArgumentWrite{
					.binding = reg, .type = rhi::ArgumentType::storageBuffer, .buffer = b});
			}
		};
		addTex(0, environmentView);
		addTex(1, gbufferPackedView);
		addTex(2, sceneDepthView);
		addBuf(3, instanceShadingBuffer);
		addTex(4, gbuffer0View);
		addBuf(5, vertexArenaBuffer);
		addBuf(6, indexArenaBuffer);
		addBuf(7, pointLightBuffer);
		addBuf(8, spotLightBuffer);
		addTex(9, prevHDRView);
		srvWrites.push_back(rhi::ArgumentWrite{
			.binding = 10, .type = rhi::ArgumentType::accelerationStructure, .accelerationStructure = tlas});
		addTex(11, prevDepthView);
		addBuf(12, materialBuffer);
		addBuf(13, activeReflectionTilesBuffer);
		addBuf(14, radianceCacheReadBuffer);
		addBuf(15, !sharcHashEntriesBuffer.isNull() ? sharcHashEntriesBuffer : radianceCacheReadBuffer);
		addBuf(528, m_rays->scene.geometryMaterialDB.getEmissiveLightBuffer());
		const uint32_t texLimit = static_cast<uint32_t>(std::min<size_t>(
			bindlessMaterialTextures.size(), GPUGeometryMaterialDB::kMaxBindlessMaterialTextures));
		for (uint32_t i = 0; i < texLimit; ++i)
		{
			if (!bindlessMaterialTextures[i].isNull())
			{
				srvWrites.push_back(rhi::ArgumentWrite{
					.binding = 16u,
					.arrayElement = i,
					.type = rhi::ArgumentType::sampledTexture,
					.textureView = bindlessMaterialTextures[i],
				});
			}
		}

		std::array<rhi::ArgumentWrite, 4> uavWrites{{
			rhi::ArgumentWrite{.binding = 0, .type = rhi::ArgumentType::storageTexture, .textureView = outputView},
			rhi::ArgumentWrite{.binding = 1, .type = rhi::ArgumentType::storageBuffer,
			                   .buffer = radianceCacheWriteBuffer},
			rhi::ArgumentWrite{.binding = 2, .type = rhi::ArgumentType::storageBuffer,
			                   .buffer = m_policy.hybridTelemetry.getCounterBuffer()},
			rhi::ArgumentWrite{.binding = 3, .type = rhi::ArgumentType::storageTexture,
			                   .textureView = specularOutputView},
		}};
		const std::array<rhi::ArgumentWrite, 1> smpWrites{{
			rhi::ArgumentWrite{.binding = 0, .type = rhi::ArgumentType::sampler, .sampler = linearSampler},
		}};
		const std::array<rhi::ArgumentWrite, 1> cbvWrites{{
			rhi::ArgumentWrite{
				.binding = 0, .type = rhi::ArgumentType::uniformBuffer,
				.buffer = cbvBuffer, .offset = cbvOffset, .size = cbvSize
			},
		}};

		const uint32_t f = frameIndex % 3u;
		const uint32_t v = passVariantIndex & 1u;
		result.srv = m_rays->passes.rtgiSrvTables[f][v];
		result.uav = m_rays->passes.rtgiUavTables[f][v];
		result.sampler = m_rays->passes.rtgiSamplerTables[f][v];
		result.cbv = m_rays->passes.rtgiCbvTables[f][v];
		if (result.srv.isNull() || result.uav.isNull() || result.sampler.isNull() || result.cbv.isNull())
		{
			return {};
		}
		rhi::Device& dev = m_submission.getRHIDevice();
		dev.updateArgumentTable(result.srv, srvWrites);
		dev.updateArgumentTable(result.uav, uavWrites);
		dev.updateArgumentTable(result.sampler, smpWrites);
		dev.updateArgumentTable(result.cbv, cbvWrites);
		return result;
	}
}
