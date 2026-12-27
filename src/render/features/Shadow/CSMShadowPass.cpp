#include "CSMShadowPass.h"
#include <stdexcept>
#include "../../pipelines/RTPipeline.h"
#include "../../raytracing/RTSubstituteCounters.h"

#include "../../resources/ArgumentTables.h"
#include "CSMShadowResources.h"
#include "../../draw/DrawStreamRecorder.h"
#include "../../graph/PassBindings.h"
#include "../../renderer/RenderTypes.h"
#include "../../draw/VisibilityFrame.h"
#include "../../../core/logger.h"
#include "../../../../shaders/shader_io.h"

#include <algorithm>
#include <array>
#include <span>

namespace demo
{
	namespace
	{
		static_assert(kMaxCSMCascadeCount == static_cast<uint32_t>(shaderio::LCascadeCount),
		              "CSMShadowPassView cascade array capacity must match shaderio::LCascadeCount");

		shaderio::ShadowCullPushConstants buildShadowCullPushConstants(const CSMShadowResources& csm,
		                                                               uint32_t cascadeIndex,
		                                                               uint32_t objectCount)
		{
			shaderio::ShadowCullPushConstants pushConstants{};
			const shaderio::ShadowUniforms* shadowUniforms = csm.getShadowUniformsData();
			if (shadowUniforms == nullptr || cascadeIndex >= csm.getCascadeCount()
				|| cascadeIndex >= shaderio::LCascadeCount)
			{
				return pushConstants;
			}

			const CSMShadowResources::CascadeData& cascadeData = csm.getCascadeData(cascadeIndex);
			const auto& frustumPlanes = cascadeData.cullingPlanes;
			for (uint32_t planeIndex = 0; planeIndex < shaderio::LGPUCullingFrustumPlaneCount; ++planeIndex)
			{
				pushConstants.frustumPlanes[planeIndex] = frustumPlanes[planeIndex];
			}
			pushConstants.objectCount = objectCount;
			return pushConstants;
		}

		rhi::RenderEncoder* beginCascadeDepthPass(
			rhi::CommandBuffer& commandBuffer,
			const std::array<rhi::TextureViewHandle, kMaxCSMCascadeCount>& cascadeViews,
			const rhi::TextureHandle cascadeTexture,
			const rhi::Extent2D extent,
			const uint32_t cascadeIndex)
		{
			const rhi::TextureViewHandle cascadeView =
				cascadeIndex < cascadeViews.size() ? cascadeViews[cascadeIndex] : rhi::TextureViewHandle{};
			const rhi::DepthTargetDesc depthTarget{
				.texture = cascadeTexture,
				.view = cascadeView,
				.state = rhi::ResourceState::DepthStencilAttachment,
				.loadOp = rhi::LoadOp::clear,
				.storeOp = rhi::StoreOp::store,
				.clearValue = {0.0f, 0},
			};

			const rhi::RenderPassDesc passDesc{
				.renderArea = {{0, 0}, extent},
				.colorTargets = {},
				.depthTarget = &depthTarget,
			};
			return commandBuffer.beginRenderPass(passDesc);
		}

		void recordClearOnlyCascades(
			rhi::CommandBuffer& commandBuffer,
			const std::array<rhi::TextureViewHandle, kMaxCSMCascadeCount>& cascadeViews,
			const rhi::TextureHandle cascadeTexture,
			const rhi::Extent2D extent,
			const uint32_t cascadeCount)
		{
			for (uint32_t cascadeIndex = 0; cascadeIndex < cascadeCount; ++cascadeIndex)
			{
				beginCascadeDepthPass(commandBuffer, cascadeViews, cascadeTexture, extent, cascadeIndex);
				commandBuffer.endEncoding();
			}
		}
	}

	CSMShadowPass::CSMShadowPass(Bindings bindings)
		: m_bindings(bindings)
	{
	}

	PassNode::HandleSlice<PassResourceDependency> CSMShadowPass::getDependencies() const
	{
		static const std::array<PassResourceDependency, 1> dependencies = {
			PassResourceDependency::texture(kPassCSMShadowHandle, ResourceAccess::write,
			                                rhi::StageFlags::rasterDepthOut, rhi::HazardFlags::depthStencil,
			                                rhi::ResourceState::DepthStencilAttachment).required(),
		};
		return {dependencies.data(), static_cast<uint32_t>(dependencies.size())};
	}

	void CSMShadowPass::execute(const PassContext& context) const
	{
		if (m_bindings.csmResources == nullptr || context.commandBuffer == nullptr
			|| context.passBindings == nullptr || m_visibility == nullptr)
		{
			return;
		}
		// A314: binding environment comes from the frame, not from renderer getters.
		const PassBindings& bindings = *context.passBindings;
		const VisibilityFrameData& visibility = *m_visibility;
		// The schedule, not the renderer, decides whether the ray-traced direct-light substitute is
		// active (T022): a pass either appears in FeatureSchedule or it does not run.
		if (m_rtSchedule != nullptr && m_rtSchedule->suppresses(RTSubstitute::ShadowMap))
		{
			if (m_bindings.substituteCounters != nullptr)
			{
				++m_bindings.substituteCounters->suppressed[static_cast<uint32_t>(RTSubstituteWork::csmShadow)];
			}
			return;
		}
		if (m_bindings.substituteCounters != nullptr)
		{
			++m_bindings.substituteCounters->executed[static_cast<uint32_t>(RTSubstituteWork::csmShadow)];
		}

		const CSMShadowResources& csm = *m_bindings.csmResources;
		const uint32_t cascadeCount = std::min(csm.getCascadeCount(), kMaxCSMCascadeCount);
		const rhi::Extent2D cascadeExtent = csm.getCascadeExtent();
		const uint32_t frameIndex = context.frameIndex;
		const uint32_t shadowMeshCount = static_cast<uint32_t>(m_casters.meshes.size());
		const bool hasPassInputs = context.params != nullptr && context.transientAllocator != nullptr;
		const bool hasShadowCasters = !m_casters.meshes.empty()
			&& !m_casters.vertices.isNull() && !m_casters.indices.isNull();
		const shaderio::ShadowUniforms* shadowData = csm.getShadowUniformsData();
		const PipelineHandle csmOpaquePipeline = m_bindings.opaquePipeline;
		const PipelineHandle csmAlphaTestPipeline = m_bindings.alphaTestPipeline;
		const PipelineHandle computePipeline = m_bindings.cullingPipeline;
		const rhi::ArgumentTableHandle computeTable = m_bindings.cullingArgumentTable;
		const rhi::ArgumentTableHandle materialTable = bindings.materialArgumentTable;
		const rhi::ArgumentTableHandle cameraTable = bindings.cameraArgumentTable;
		const rhi::BufferHandle shadowIndirectBufferRHI = m_bindings.shadowIndirectBuffer;
		const rhi::BufferHandle vertexBufferRHI = m_bindings.shadowPackedVertexBuffer;
		const rhi::BufferHandle indexBufferRHI = m_bindings.shadowPackedIndexBuffer;
		const uint32_t shadowIndirectCapacity = m_bindings.shadowIndirectCapacity;
		uint32_t dynamicCaster = UINT32_MAX;
		uint32_t opaqueShadowMeshCount = 0u;
		bool alphaTestPrefixReached = false;
		bool shadowMeshesPartitioned = true;
		if (!m_casters.meshes.empty())
		{
			for (uint32_t meshIndex = 0; meshIndex < shadowMeshCount; ++meshIndex)
			{
				if (m_casters.meshes[meshIndex].dynamicShadowCaster)
                {
                    if (dynamicCaster != UINT32_MAX)
                        throw std::invalid_argument("Only one dynamic caster is supported");
#ifndef MGIP_DYNAMIC_CSM
                    throw std::invalid_argument("Dynamic caster requires dynamic CSM");
#else
                    dynamicCaster = meshIndex;
#endif
                }
				const bool alphaTest =
					m_casters.meshes[meshIndex].drawData.alphaMode == shaderio::LAlphaMask;
				alphaTestPrefixReached = alphaTestPrefixReached || alphaTest;
				if (!alphaTestPrefixReached)
				{
					++opaqueShadowMeshCount;
				}
				else if (!alphaTest)
				{
					shadowMeshesPartitioned = false;
					break;
				}
			}
		}
		if (!shadowMeshesPartitioned)
		{
			// Preserve alpha-cutout correctness for external scene sources that do
			// not provide the opaque-prefix ordering used by the built-in loaders.
			opaqueShadowMeshCount = 0u;
		}
		const uint32_t alphaTestShadowMeshCount = shadowMeshCount - opaqueShadowMeshCount;
		const std::array<rhi::ArgumentTableHandle, kMaxCSMCascadeCount>& drawTables =
			m_bindings.cascadeDrawArgumentTables;
		bool hasDrawArgumentTables = cascadeCount > 0u;
		for (uint32_t cascadeIndex = 0; cascadeIndex < cascadeCount; ++cascadeIndex)
		{
			hasDrawArgumentTables = hasDrawArgumentTables && !drawTables[cascadeIndex].isNull();
		}

		const bool hasShadowIndirectBuffer = shadowIndirectBufferRHI.isValid();
		const bool hasGeometryBuffers = vertexBufferRHI.isValid() && indexBufferRHI.isValid();
		const bool hasShadowPipelines =
			(opaqueShadowMeshCount == 0u || !csmOpaquePipeline.isNull())
			&& (alphaTestShadowMeshCount == 0u || !csmAlphaTestPipeline.isNull());
		const bool canDrawShadows = hasPassInputs && hasShadowCasters && shadowData != nullptr
			&& hasShadowPipelines && !computePipeline.isNull() && !computeTable.isNull()
			&& !materialTable.isNull() && !cameraTable.isNull() && hasDrawArgumentTables
			&& hasShadowIndirectBuffer && hasGeometryBuffers && shadowIndirectCapacity >= shadowMeshCount;
		const CSMShadowResources::FrameData& csmFrameData = csm.getFrameData();
		const CSMShadowCacheIdentity cacheIdentity{
			.cascadeTexture = csm.getCascadeImage(),
			.vertexBuffer = vertexBufferRHI,
			.indexBuffer = indexBufferRHI,
			.shadowContentVersion = m_casters.contentVersion,
			.shadowMeshCount = shadowMeshCount,
			.opaqueShadowMeshCount = opaqueShadowMeshCount,
			.cascadeCount = cascadeCount,
		};
		CSMShadowCacheIdentity commandWarmupIdentity = cacheIdentity;
		commandWarmupIdentity.shadowContentVersion = 0u;
		if (commandWarmupIdentity != m_commandWarmupIdentity)
		{
			m_commandWarmupIdentity = commandWarmupIdentity;
			m_commandWarmupPassCounts.fill(0u);
		}
		const uint32_t activeCascadeMask =
			cascadeCount == 0u ? 0u : (1u << cascadeCount) - 1u;
		// The first pass can coincide with scene activation, when sibling draw passes
		// are still absent. A second cycle warms the frame allocator's combined workload.
		constexpr uint8_t commandWarmupPassesPerSlot = 2u;
		const bool commandWarmupRequired =
			frameIndex < m_commandWarmupPassCounts.size()
			&& m_commandWarmupPassCounts[frameIndex] < commandWarmupPassesPerSlot;
		uint32_t dirtyCascadeMask =
			hasShadowCasters && shadowData != nullptr
				? m_cache.dirtyCascadeMask(csmFrameData, cacheIdentity)
				: 0u;
#ifdef HMOBILE_CINEMATIC
		// Only the near cascade follows wind. The far cascades retain their
		// stable rest pose. Keep updating past the trail entrance.
		const auto* eye = context.params ? context.params->cameraUniforms : nullptr;
		const bool wind = eye && eye->shadowDirectionAndSlopeBias.y == 1.f
		                  && eye->shadowDirectionAndSlopeBias.z > 0.f;
		if (wind && canDrawShadows && cascadeCount > 0)
			dirtyCascadeMask |= 1u;
#endif
		if (commandWarmupRequired && hasShadowCasters && shadowData != nullptr)
		{
			dirtyCascadeMask |= activeCascadeMask;
		}
#ifdef MGIP_FRAME_TRACE
		if (canDrawShadows)
		{
			m_requestedLayers += cascadeCount;
			for (uint32_t layer = 0; layer < cascadeCount; ++layer)
				m_renderedLayers += (dirtyCascadeMask >> layer) & 1u;
			if (++m_sampleFrames == 300)
			{
				LOGI("[FrameTrace] csm rendered=%u requested=%u end=%llu", m_renderedLayers, m_requestedLayers,
				     static_cast<unsigned long long>(context.frameNumber));
				m_sampleFrames = m_renderedLayers = m_requestedLayers = 0;
			}
		}
#endif
#ifdef MGIP_DYNAMIC_CSM
		if (canDrawShadows && dynamicCaster != UINT32_MAX && dynamicCaster >= opaqueShadowMeshCount)
			throw std::runtime_error("Dynamic shadow caster must be opaque");
		dirtyCascadeMask |= 1u << cascadeCount;
#endif
		context.commandBuffer->beginEvent("CSMShadow");
		const bool hasAutomationDebugMarker =
			context.params != nullptr && !context.params->automationDebugMarker.empty();
		if (hasAutomationDebugMarker)
		{
			context.commandBuffer->beginEvent(context.params->automationDebugMarker.c_str());
		}
		if (dirtyCascadeMask == 0u && hasShadowCasters && shadowData != nullptr)
		{
			if (hasAutomationDebugMarker)
			{
				context.commandBuffer->endEvent();
			}
			context.commandBuffer->endEvent();
			return;
		}
		if (!canDrawShadows)
		{
			if (hasPassInputs && hasShadowCasters && hasShadowIndirectBuffer && hasDrawArgumentTables
				&& shadowIndirectCapacity < shadowMeshCount)
			{
				LOGW("Clearing CSMShadow: indirect capacity %u smaller than shadow mesh count %u",
				     shadowIndirectCapacity,
				     shadowMeshCount);
			}
			else if (hasPassInputs && hasShadowCasters && (computePipeline.isNull() || computeTable.isNull()))
			{
				LOGW("Clearing CSMShadow: shadow indirect culling pipeline is unavailable");
			}
			m_cache.invalidate();
			recordClearOnlyCascades(
				*context.commandBuffer, m_bindings.cascadeViews, csm.getCascadeImage(), cascadeExtent, csm.getLayerCount());
			if (hasAutomationDebugMarker)
			{
				context.commandBuffer->endEvent();
			}
			context.commandBuffer->endEvent();
			return;
		}

		bool recordedPreviousCascade = false;
		for (uint32_t cascadeIndex = 0; cascadeIndex < csm.getLayerCount(); ++cascadeIndex)
		{
			const bool dynamicLayer = cascadeIndex >= cascadeCount;
			const uint32_t cascadeBit = 1u << cascadeIndex;
			if ((dirtyCascadeMask & cascadeBit) == 0u)
			{
				continue;
			}
			if (recordedPreviousCascade)
			{
				// The previous cascade consumed this frame's indirect arguments at commandInput;
				// wait before current compute overwrites them. The Vulkan readBeforeWrite source
				// access mask also contains shader reads; validation requirements for mixed depth and shader access
				// require a shader source stage, so include the already-completed producer compute.
				// The preceding compute->commandInput barrier already orders it before the draw.
				context.commandBuffer->barrier(rhi::StageFlags::commandInput | rhi::StageFlags::compute,
				                               rhi::StageFlags::compute,
				                               rhi::HazardFlags::readBeforeWrite);
			}

			auto pushConstants = buildShadowCullPushConstants(csm, dynamicLayer ? 0u : cascadeIndex, shadowMeshCount);
#ifdef MGIP_DYNAMIC_CSM
			pushConstants.dynamicCasterIndex = dynamicCaster;
			pushConstants.dynamicLayer = dynamicLayer ? 1u : 0u;
#endif
			rhi::ComputeEncoder* cenc = context.commandBuffer->beginComputePass();
			cenc->setPipeline(computePipeline);
			cenc->setArgumentTable(0, computeTable);
			cenc->setRootConstants(kPrimaryRootConstantsSlot, std::as_bytes(std::span{&pushConstants, 1}));
			cenc->dispatch(rhi::DispatchDesc{
				dynamicLayer ? 1u : (shadowMeshCount + shaderio::LGPUCullingThreadCount - 1u) / shaderio::LGPUCullingThreadCount,
				1u, 1u
			});
			context.commandBuffer->endEncoding();

			// Same-pass barrier: per-cascade culling writes indirect draw arguments
			// consumed by drawIndexedIndirect below inside the same cascade pass.
			context.commandBuffer->barrier(rhi::StageFlags::compute, rhi::StageFlags::commandInput,
			                               rhi::HazardFlags::drawArguments);
			const uint32_t indirectCommandStride = visibility.indirectCommandStride;
			const rhi::DrawIndirectDesc opaqueShadowDraw{
				.argsBuffer = shadowIndirectBufferRHI,
				.offset = 0,
				.drawCount = dynamicLayer ? 1u : opaqueShadowMeshCount,
				.stride = indirectCommandStride,
			};
			const rhi::DrawIndirectDesc alphaTestShadowDraw{
				.argsBuffer = shadowIndirectBufferRHI,
				.offset = static_cast<uint64_t>(opaqueShadowMeshCount) * indirectCommandStride,
				.drawCount = alphaTestShadowMeshCount,
				.stride = indirectCommandStride,
			};
			if (opaqueShadowMeshCount > 0u && (!dynamicLayer || dynamicCaster != UINT32_MAX))
			{
				context.commandBuffer->prepareIndexedIndirect(rhi::PrepareIndexedIndirectDesc{
					.draw = opaqueShadowDraw,
					.indexBuffer = indexBufferRHI,
					.indexBufferOffset = 0,
					.indexFormat = rhi::IndexFormat::uint32,
					.topology = rhi::PrimitiveTopology::triangleList,
				});
			}
			if (!dynamicLayer && alphaTestShadowMeshCount > 0u)
			{
				context.commandBuffer->prepareIndexedIndirect(rhi::PrepareIndexedIndirectDesc{
					.draw = alphaTestShadowDraw,
					.indexBuffer = indexBufferRHI,
					.indexBufferOffset = 0,
					.indexFormat = rhi::IndexFormat::uint32,
					.topology = rhi::PrimitiveTopology::triangleList,
				});
			}

			const uint32_t actorSize = csm.getDynamicResolution();
			auto renderExtent = dynamicLayer ? rhi::Extent2D{actorSize, actorSize} : cascadeExtent;
			const auto viewportExtent = renderExtent;
			float origin = 0.f;
#ifdef HMOBILE_CINEMATIC
			if (wind && cascadeIndex == 0u)
			{
				// Translate the original viewport by an integer number of texels.
				// Keep the projection, depth, and derivatives identical while
				// limiting Metal's tile load/store to the old scissor footprint.
				const auto side = std::min(renderExtent.width, uint32_t(eye->shadowDirectionAndSlopeBias.z));
				origin = -float((renderExtent.width - side) / 2u);
				renderExtent = {side, side};
			}
#endif
			auto* enc = beginCascadeDepthPass(*context.commandBuffer, m_bindings.cascadeViews,
											  csm.getCascadeImage(), renderExtent, cascadeIndex);
			enc->setViewport({origin, origin, float(viewportExtent.width), float(viewportExtent.height), 0.f, 1.f});
			enc->setScissor({{0, 0}, renderExtent});

			enc->setPipeline(
				opaqueShadowMeshCount > 0u ? csmOpaquePipeline : csmAlphaTestPipeline);
			enc->setArgumentTable(rhi::ShaderStage::fragment, shaderio::LSetTextures, materialTable);

			shaderio::CameraUniforms cascadeCamera{};
			// The shadow shaders consume only the cascade transform and caster-bias fields.
			// Leave the remaining camera fields value-initialized instead of deriving
			// unused inverse and temporal matrices for every cascade.
			cascadeCamera.viewProjection = shadowData->cascadeViewProjection[cascadeIndex];
			const float casterNormalBias = csmFrameData.normalBiasWorld;
			const glm::vec3 dirToLight = -csmFrameData.lightDirection;
			cascadeCamera.shadowConstantBias = 0.0f; // Receiver depth bias is applied once in LightPass.
			cascadeCamera.shadowDirectionAndSlopeBias = glm::vec4(dirToLight, casterNormalBias);
#ifdef HMOBILE_CINEMATIC
			if (wind && cascadeIndex == 0u)
			{
				cascadeCamera.cameraPosition.x = 1.f;
				cascadeCamera.shadowConstantBias = eye->shadowConstantBias;
			}
#endif
			const TransientAllocator::Allocation cameraAlloc = context.transientAllocator->allocateAndWrite(
				cascadeCamera, 256);

			enc->setDynamicBuffer(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, {},
			                      cameraAlloc.offset, 0);
			enc->setDynamicBuffer(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, {}, 0, 0);
			enc->setArgumentTable(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, cameraTable);

			const rhi::ArgumentTableHandle drawTable = drawTables[dynamicLayer ? 0u : cascadeIndex];
			enc->setArgumentTable(rhi::ShaderStage::allGraphics, shaderio::LSetDraw, drawTable);

			constexpr uint64_t vertexOffset = 0;
			enc->bindVertexBuffer(0, vertexBufferRHI, vertexOffset);
			enc->bindIndexBuffer(indexBufferRHI, 0, rhi::IndexFormat::uint32);
			if (opaqueShadowMeshCount > 0u && (!dynamicLayer || dynamicCaster != UINT32_MAX))
			{
				DrawStreamRecorder::recordIndexedIndirect(*enc, opaqueShadowDraw);
			}
			if (!dynamicLayer && alphaTestShadowMeshCount > 0u)
			{
				enc->setPipeline(csmAlphaTestPipeline);
				DrawStreamRecorder::recordIndexedIndirect(*enc, alphaTestShadowDraw);
			}

			context.commandBuffer->endEncoding();
			recordedPreviousCascade = true;
		}
		m_cache.publish(csmFrameData, cacheIdentity, dirtyCascadeMask);
		if (frameIndex < m_commandWarmupPassCounts.size()
			&& m_commandWarmupPassCounts[frameIndex] < commandWarmupPassesPerSlot)
		{
			++m_commandWarmupPassCounts[frameIndex];
		}

		if (hasAutomationDebugMarker)
		{
			context.commandBuffer->endEvent();
		}
		context.produced();
		context.commandBuffer->endEvent();
	}
} // namespace demo
