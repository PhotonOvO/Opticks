#include "DepthPrepass.h"
#ifdef HMOBILE_CINEMATIC
#include "GrassRaster.h"
#endif

#include "../../resources/ArgumentTables.h"
#include "../../draw/DrawStreamRecorder.h"
#include "../../graph/PassBindings.h"
#include "../../renderer/RenderTypes.h"
#include "../../resources/ShaderInterop.h"
#include "../../draw/VisibilityFrame.h"
#include "../../draw/VisibilityResources.h"
#include "../../gpu_scene/MeshRecord.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

namespace demo
{
	DepthPrepass::DepthPrepass(Bindings bindings)
		: m_bindings(std::move(bindings))
	{
	}

	PassNode::HandleSlice<PassResourceDependency> DepthPrepass::getDependencies() const
	{
		static const std::array<PassResourceDependency, 2> dependencies = {
			PassResourceDependency::buffer(kPassVertexBufferHandle, ResourceAccess::read, rhi::StageFlags::vertexShader, rhi::HazardFlags::bufferWrites).optional(),
			PassResourceDependency::texture(kPassSceneDepthHandle, ResourceAccess::write, rhi::StageFlags::rasterDepthOut, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::DepthStencilAttachment).required(),
		};
		return {dependencies.data(), static_cast<uint32_t>(dependencies.size())};
	}

	bool DepthPrepass::shouldRecord(const PassContext& context) const
	{
#ifdef HMOBILE_APPLE_TILE
		// TileDeferred overwrites depth. Only bootstrap it for a consumer.
		if (context.params && !context.params->debugOptions.enableGPUOcclusionCulling &&
		    !context.params->debugOptions.enableGPUMeshletOcclusionCulling &&
		    !context.params->debugOptions.enableSSR && !context.params->debugOptions.enableAO)
			return false;
#endif
		return context.commandBuffer && context.transientAllocator && context.passBindings && m_visibility
			&& context.params && context.params->frameTargets
			&& !context.params->frameTargets->surface.sceneDepthView.isNull();
	}

	void DepthPrepass::execute(const PassContext& context) const
	{
		if (context.params == nullptr || context.transientAllocator == nullptr
			|| context.commandBuffer == nullptr
			|| context.passBindings == nullptr || m_visibility == nullptr)
		{
			return;
		}
		// A314: binding environment comes from the frame, not from renderer getters.
		const PassBindings& bindings = *context.passBindings;
		const VisibilityFrameData& visibility = *m_visibility;
		const DepthPrepassView& view = m_bindings.view;

		context.commandBuffer->beginEvent("DepthPrepass");

		const RenderFrameTargets* frameTargets = context.params->frameTargets;
		if (frameTargets == nullptr || frameTargets->surface.sceneDepthView.isNull())
		{
			context.commandBuffer->endEvent();
			return;
		}
		const rhi::Extent2D extent = frameTargets->surface.sceneDepthExtent;

		const rhi::DepthTargetDesc depthTarget{
			.texture = {},
			.view = frameTargets->surface.sceneDepthView,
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

		bool drawReady = false;
		rhi::BufferHandle vertexBuffer{};
		rhi::BufferHandle indexBuffer{};
		rhi::ArgumentTableHandle cameraTable{};
		rhi::ArgumentTableHandle mdiDrawTable{};
		rhi::ArgumentTableHandle drawTable{};
		rhi::DrawIndirectCountDesc opaqueDraw{};
		rhi::DrawIndirectCountDesc alphaDraw{};
#ifdef HMOBILE_CINEMATIC
        const bool subset = context.cameraAllocValid && m_bindings.device && !context.params->staticOccluders.empty();
        if (subset)
        {
            if (!m_staticDepth || !m_staticDepth->matches(context, view.sceneTopologyVersion))
                m_staticDepth = std::make_shared<StaticOccluders>(*m_bindings.device, m_bindings.depthFormat,
                                                                 context, view.sceneTopologyVersion);
        }
        else
#endif
		if (context.cameraAllocValid
#ifdef HMOBILE_APPLE_TILE
            // Tile GBuffer clears and rewrites depth. Only Hi-Z needs bootstrap geometry.
            && (context.params->debugOptions.enableGPUOcclusionCulling ||
                context.params->debugOptions.enableGPUMeshletOcclusionCulling)
#endif
        )
		{
			cameraTable = bindings.cameraArgumentTable;
			drawTable = bindings.drawArgumentTable;

			uint32_t previousIndirectObjectCount = 0u;
			uint32_t previousFrameIndex = 0u;
			bool previousRawBootstrapValid = false;
			if (view.visibilityResources != nullptr
				&& view.frameSlotCount > 0u && context.frameIndex < view.frameSlotCount
				&& view.visibilityResources->bootstrap.rawSlots() == view.frameSlotCount)
			{
				previousFrameIndex = (context.frameIndex + view.frameSlotCount - 1u) % view.frameSlotCount;
				if (view.visibilityResources->bootstrap.previousRaw(previousFrameIndex,
				                                                    view.sceneTopologyVersion,
				                                                    previousIndirectObjectCount)
					&& !view.previousRawIndirectBuffer.isNull()
					&& !view.previousRawCountBuffer.isNull())
				{
					previousRawBootstrapValid = true;
				}
			}
			uint32_t previousOpaqueCapacity = 0u;
			uint32_t previousAlphaCapacity = 0u;
			const bool previousSortedBootstrapValid = previousRawBootstrapValid
				&& view.visibilityResources != nullptr
				&& view.visibilityResources->bootstrap.previousSorted(previousFrameIndex,
				                                                      view.sceneTopologyVersion,
				                                                      previousOpaqueCapacity,
				                                                      previousAlphaCapacity);
			const rhi::BufferHandle previousBootstrapIndirectBuffer =
#ifdef MGIP_TILE_DEPTH
				// Visibility sort only owns the main draws. The depth subset lives
				// in the fifth segment of the preceding raw stream.
				rhi::BufferHandle{};
#else
				previousSortedBootstrapValid
				                                                          ? view.previousSortedIndirectBuffer
				                                                          : rhi::BufferHandle{};
#endif
			const rhi::BufferHandle indirectBuffer = !previousBootstrapIndirectBuffer.isNull()
				                                         ? previousBootstrapIndirectBuffer
				                                         : (previousRawBootstrapValid
					                                            ? view.previousRawIndirectBuffer
					                                            : rhi::BufferHandle{});
			const rhi::BufferHandle countBuffer = previousRawBootstrapValid
				                                      ? view.previousRawCountBuffer
				                                      : rhi::BufferHandle{};
			const uint32_t indirectCommandStride = visibility.indirectCommandStride;
			mdiDrawTable = view.mdiDrawArgumentTable;
			if (previousRawBootstrapValid && !indirectBuffer.isNull() && !countBuffer.isNull()
				&& previousIndirectObjectCount > 0u && !drawTable.isNull() && !mdiDrawTable.isNull())
			{
				vertexBuffer = view.vertexBuffer;
				indexBuffer = view.indexBuffer;
				if (view.hasRepresentativeMesh && !vertexBuffer.isNull() && !indexBuffer.isNull())
				{
					const uint64_t opaqueCommandOffset = !previousBootstrapIndirectBuffer.isNull()
						                                     ? 0u
						                                     : static_cast<uint64_t>(previousIndirectObjectCount) *
						                                     indirectCommandStride;
					const uint64_t alphaCommandOffset = !previousBootstrapIndirectBuffer.isNull()
						                                    ? static_cast<uint64_t>(previousOpaqueCapacity) *
						                                    indirectCommandStride
						                                    : opaqueCommandOffset * 2u;
					const uint32_t opaqueMaxDrawCount = !previousBootstrapIndirectBuffer.isNull()
						                                    ? previousOpaqueCapacity
						                                    : previousIndirectObjectCount;
					const uint32_t alphaMaxDrawCount = !previousBootstrapIndirectBuffer.isNull()
						                                   ? previousAlphaCapacity
						                                   : previousIndirectObjectCount;
					if (m_bindings.recordVisibilitySource)
					{
						m_bindings.recordVisibilitySource(true,
						                                  !previousBootstrapIndirectBuffer.isNull(),
						                                  previousIndirectObjectCount,
						                                  opaqueMaxDrawCount,
						                                  alphaMaxDrawCount);
					}

					opaqueDraw = rhi::DrawIndirectCountDesc{
						.argsBuffer = indirectBuffer,
#ifdef MGIP_TILE_DEPTH
						.argsOffset = opaqueCommandOffset * 4u,
#else
						.argsOffset = opaqueCommandOffset,
#endif
						.countBuffer = countBuffer,
						.countBufferOffset = offsetof(shaderio::GPUCullDrawCounts, opaqueCount),
						.maxDrawCount = opaqueMaxDrawCount,
						.stride = indirectCommandStride,
					};
					alphaDraw = rhi::DrawIndirectCountDesc{
						.argsBuffer = indirectBuffer,
						.argsOffset = alphaCommandOffset,
						.countBuffer = countBuffer,
						.countBufferOffset = offsetof(shaderio::GPUCullDrawCounts, alphaTestCount),
						.maxDrawCount = alphaMaxDrawCount,
						.stride = indirectCommandStride,
					};
					context.commandBuffer->prepareIndexedIndirectCount(rhi::PrepareIndexedIndirectCountDesc{
						.draw = opaqueDraw,
						.indexBuffer = indexBuffer,
						.indexBufferOffset = 0,
						.indexFormat = rhi::IndexFormat::uint32,
						.topology = rhi::PrimitiveTopology::triangleList,
					});
#if !defined(MGIP_TILE_DEPTH) && !defined(HMOBILE_APPLE_TILE)
					context.commandBuffer->prepareIndexedIndirectCount(rhi::PrepareIndexedIndirectCountDesc{
						.draw = alphaDraw,
						.indexBuffer = indexBuffer,
						.indexBufferOffset = 0,
						.indexFormat = rhi::IndexFormat::uint32,
						.topology = rhi::PrimitiveTopology::triangleList,
					});
#endif
					drawReady = true;
				}
			}
		}

		rhi::RenderEncoder* enc = context.commandBuffer->beginRenderPass(passDesc);
		enc->setViewport(rhi::Viewport{
			0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f, 1.0f
		});
		enc->setScissor(rhi::Rect2D{{0, 0}, extent});
#ifdef HMOBILE_CINEMATIC
        if (subset) m_staticDepth->draw(context, *enc);
#endif
		if (drawReady)
		{
			enc->setPipeline(view.opaqueMDIPipeline);
			enc->bindVertexBuffer(0, vertexBuffer, 0);
			enc->bindIndexBuffer(indexBuffer, 0, rhi::IndexFormat::uint32);
			enc->setArgumentTable(rhi::ShaderStage::fragment, shaderio::LSetTextures,
			                      bindings.materialArgumentTable);
			if (!cameraTable.isNull())
			{
				enc->setDynamicBuffer(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, {},
				                      context.cameraAlloc.offset, 0);
				enc->setDynamicBuffer(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, {}, 0, 0);
				enc->setArgumentTable(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, cameraTable);
			}
			enc->setArgumentTable(rhi::ShaderStage::allGraphics, shaderio::LSetDraw, mdiDrawTable);
			DrawStreamRecorder::recordIndexedIndirectCount(*enc, opaqueDraw);

#if !defined(MGIP_TILE_DEPTH) && !defined(HMOBILE_APPLE_TILE)
			enc->setPipeline(view.alphaTestMDIPipeline);
			DrawStreamRecorder::recordIndexedIndirectCount(*enc, alphaDraw);
#endif
		}

		context.commandBuffer->endEncoding();
		context.produced();
		context.commandBuffer->endEvent();
	}
} // namespace demo
