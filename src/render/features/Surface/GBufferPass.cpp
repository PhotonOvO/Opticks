#include "GBufferPass.h"
#include "../../diagnostics/OpaqueProbe.h"
#if defined(MGIP_OPAQUE_PROBE) || defined(MGIP_FIXED_WORLD_MDI)
#include "../../../core/FrameTrace.h"
#endif
#if defined(MGIP_TILE_DEFERRED) && defined(MGIP_RASTER_LOD)
#include "../../resources/GrassRaster.h"
#endif
#include "../../graph/RenderScope.h"

#include "../../resources/ArgumentTables.h"
#include "../../draw/DrawStreamRecorder.h"
#include "../../graph/PassBindings.h"
#include "../../renderer/RenderTypes.h"
#include "../../resources/ShaderInterop.h"
#include "../../draw/VisibilityFrame.h"
#include "../../gpu_scene/MeshRecord.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <utility>

namespace demo
{
	GBufferPass::GBufferPass(Bindings bindings)
		: m_bindings(std::move(bindings))
	{
	}

	PassNode::HandleSlice<PassResourceDependency> GBufferPass::getDependencies() const
	{
		static const std::array<PassResourceDependency, 7> dependencies = {
			PassResourceDependency::buffer(kPassVertexBufferHandle, ResourceAccess::read, rhi::StageFlags::vertexShader, rhi::HazardFlags::bufferWrites).optional(),
			// Transaction draws use per-mesh geometry and no indirect command stream.
			PassResourceDependency::buffer(kPassGPUCullIndirectBufferHandle, ResourceAccess::read,
#ifdef MGIP_OPAQUE_INSTANCING
				rhi::StageFlags::commandInput | rhi::StageFlags::vertexShader,
				rhi::HazardFlags::drawArguments | rhi::HazardFlags::bufferWrites).optional(),
#else
				rhi::StageFlags::commandInput, rhi::HazardFlags::drawArguments).optional(),
#endif
			PassResourceDependency::buffer(kPassGPUCullDrawCountHandle, ResourceAccess::read,
				rhi::StageFlags::commandInput, rhi::HazardFlags::drawArguments).optional(),
			PassResourceDependency::texture(kPassGBuffer0Handle, ResourceAccess::write, rhi::StageFlags::rasterColorOut, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ColorAttachment).required(),
			PassResourceDependency::texture(kPassGBuffer1Handle, ResourceAccess::write, rhi::StageFlags::rasterColorOut, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ColorAttachment).required(),
			PassResourceDependency::texture(kPassGBuffer2Handle, ResourceAccess::write, rhi::StageFlags::rasterColorOut, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ColorAttachment).required(),
			PassResourceDependency::texture(kPassSceneDepthHandle, ResourceAccess::write, rhi::StageFlags::rasterDepthOut, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::DepthStencilAttachment).required().overwrite(),
		};
		return {dependencies.data(), static_cast<uint32_t>(dependencies.size())};
	}

	bool GBufferPass::shouldRecord(const PassContext& context) const
	{
		if (!context.commandBuffer || !context.transientAllocator || !context.passBindings || !m_visibility
			|| !context.params || !context.params->frameTargets) return false;
		const auto& surface = context.params->frameTargets->surface;
        constexpr uint32_t requiredColors = kPackedGBufferTargetCount;
        for (uint32_t i = 0; i < requiredColors; ++i)
            if (surface.gbufferViews[i].isNull()) return false;
		return !surface.sceneDepthView.isNull() && surface.sceneDepthExtent.width && surface.sceneDepthExtent.height;
	}

	void GBufferPass::execute(const PassContext& context) const { recordSurface(context,nullptr); }

#ifdef DEMO_HAS_TVB2
    TVB2Surface* GBufferPass::prepareTVB2(const PassContext& context) const
    {
        TVB2Target target{};
        std::vector<TVB2Instance> draws;
        if (!context.params->cameraUniforms || !m_bindings.collectTVB2 ||
            !m_bindings.collectTVB2(target,draws))
        {
            // Only the retired slot may be released on a settings change.
            if (context.frameIndex < m_tvbSlots.size()) m_tvbSlots[context.frameIndex].reset();
            return nullptr;
        }
        uint64_t count = 0;
        for (const auto& item : draws) count += item.mesh->indexCount/3;
        if (!count || count > UINT32_MAX-1023u) return nullptr;
        if (m_tvbSlots.size() <= context.frameIndex) m_tvbSlots.resize(context.frameIndex+1);
        auto& slot = m_tvbSlots[context.frameIndex];
        const auto triangles = static_cast<uint32_t>(count);
        const auto instances = static_cast<uint32_t>(draws.size());
        if (!slot || !slot->fits(target,triangles,instances))
        {
            try { slot = std::make_unique<TVB2Surface>(target,triangles,instances); }
            catch (const std::runtime_error& e)
            {
                LOGW("[HMobile] TVB2 unavailable, using hardware raster: %s", e.what());
                return nullptr;
            }
        }
        context.commandBuffer->beginEvent("TVB2 Visibility");
        slot->prepare(*context.commandBuffer,context.params->cameraUniforms->viewProjection,draws);
        context.commandBuffer->endEvent();
        tvb2Triangles = triangles;
        return slot.get();
    }
#endif

    void GBufferPass::recordSurface(const PassContext& context,const LocalReadPhase* next) const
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
		const GBufferPassView& view = m_bindings.view;

		context.commandBuffer->beginEvent("GBufferPass");

		const RenderFrameTargets* frameTargets = context.params->frameTargets;
		if (frameTargets == nullptr || frameTargets->surface.sceneDepthView.isNull())
		{
			context.commandBuffer->endEvent();
			return;
		}
		const rhi::Extent2D extent = {frameTargets->surface.sceneDepthExtent.width, frameTargets->surface.sceneDepthExtent.height};

#ifdef MGIP_TILE_DEFERRED
		constexpr unsigned localOutputCount = 2;
#else
		constexpr unsigned localOutputCount = 1;
#endif
		std::array<rhi::RenderTargetDesc, kPackedGBufferTargetCount + localOutputCount> colorTargets{};
		for (uint32_t i = 0; i < kPackedGBufferTargetCount; ++i)
		{
			colorTargets[i] = {
				.texture = {},
				.view = frameTargets->surface.gbufferViews[i],
				.state = rhi::ResourceState::ColorAttachment,
				.loadOp = rhi::LoadOp::clear,
				.storeOp = rhi::StoreOp::store,
				.clearColor = {0.0f, 0.0f, 0.0f, 0.0f},
			};
		}

		// The previous-visible depth prepass is only a bootstrap for the Hi-Z/culling
		// passes that have already completed. Rebuild the final scene depth from the
		// authoritative current-visible stream so GBuffer and lighting consume the same
		// pose/visibility set. Clearing to 0 is the reverse-Z far value and prevents stale
		// bootstrap depth from rejecting newly exposed current-visible surfaces.
		const rhi::DepthTargetDesc depthTarget{
			.texture = {},
			.view = frameTargets->surface.sceneDepthView,
			.state = rhi::ResourceState::DepthStencilAttachment,
			.loadOp = rhi::LoadOp::clear,
			.storeOp = rhi::StoreOp::store,
			.clearValue = {0.0f, 0},
		};

		const uint32_t currentIndirectObjectCount = visibility.cullingObjectCount;
		const rhi::BufferHandle currentRawIndirectBuffer = visibility.indirectBufferRHI;
		const rhi::BufferHandle currentRawCountBuffer = visibility.drawCountBufferRHI;
		// Keep this predicate aligned with CullingPass::execute. Publishing
		// is CPU metadata for the next frame, so it is valid only when this command
		// buffer actually records the current topology's culling dispatch.
		const bool currentRawCullingProduced =
			context.params->cameraUniforms != nullptr
			&& !visibility.cullingPipeline.isNull()
			&& !visibility.cullingArgumentTable.isNull()
			&& currentIndirectObjectCount > 0u
			&& !currentRawIndirectBuffer.isNull()
			&& !currentRawCountBuffer.isNull();
		if (currentRawCullingProduced && m_bindings.publishRawCullingBootstrap)
		{
			m_bindings.publishRawCullingBootstrap(context.frameIndex, currentIndirectObjectCount);
		}
		// GPU culling already compacts opaque and alpha commands into the N and 2N
		// partitions. Material-order sorting has no correctness value for these passes;
		// only transparent draws retain the sorted visibility-patch path.
		const bool useCurrentRawStream = currentRawCullingProduced;
		if (m_bindings.recordRawVisibilitySource)
		{
			m_bindings.recordRawVisibilitySource(useCurrentRawStream, currentIndirectObjectCount);
		}

        bool resolveOpaque = false;
#if defined(MGIP_TILE_DEFERRED) && defined(MGIP_RASTER_LOD)
        GrassRaster* grass = nullptr;
        if (next && view.grassDevice && context.params->cameraUniforms && !context.params->grassPatches.empty())
        {
            if (m_grassSlots.size() <= context.frameIndex) m_grassSlots.resize(context.frameIndex + 1);
            auto& slot = m_grassSlots[context.frameIndex];
            if (!slot || !slot->fits(extent))
            {
                auto fresh = std::make_shared<GrassRaster>(*view.grassDevice);
                fresh->init(extent, view.grassColors, view.grassDepth, view.grassHdr);
                slot = std::move(fresh);
            }
            if (!context.workloadPool.isNull())
                context.commandBuffer->beginPipelineStatistics(context.workloadPool, context.tileQueryBase + grassCompute);
            if (slot->record(*context.commandBuffer, *context.params)) grass = slot.get();
            if (!context.workloadPool.isNull()) context.commandBuffer->endPipelineStatistics();
        }
#endif
#ifdef DEMO_HAS_TVB2
        auto* tvb = !next && useCurrentRawStream && context.cameraAllocValid
                  ? prepareTVB2(context) : nullptr;
        resolveOpaque = tvb != nullptr;
#endif
		bool drawReady = false;
		rhi::BufferHandle vertexBuffer{};
		rhi::BufferHandle indexBuffer{};
		rhi::ArgumentTableHandle cameraTable{};
		rhi::ArgumentTableHandle mdiDrawTable{};
		rhi::DrawIndirectCountDesc opaqueDraw{};
		rhi::DrawIndirectCountDesc alphaDraw{};
		if (context.cameraAllocValid)
		{
			const rhi::BufferHandle indirectBuffer =
				useCurrentRawStream ? currentRawIndirectBuffer : rhi::BufferHandle{};
			const rhi::BufferHandle countBuffer =
				useCurrentRawStream ? currentRawCountBuffer : rhi::BufferHandle{};
			const uint32_t indirectCommandStride = visibility.indirectCommandStride;
			cameraTable = bindings.cameraArgumentTable;
			const rhi::ArgumentTableHandle drawTable = bindings.drawArgumentTable;
			mdiDrawTable = view.mdiDrawArgumentTable;
			if (!indirectBuffer.isNull() && !countBuffer.isNull() && !drawTable.isNull() && !mdiDrawTable.isNull())
			{
				vertexBuffer = view.vertexBuffer;
				indexBuffer = view.indexBuffer;
				if (view.hasRepresentativeMesh && !vertexBuffer.isNull() && !indexBuffer.isNull())
				{
					const uint64_t opaqueCommandOffset =
						static_cast<uint64_t>(currentIndirectObjectCount) * indirectCommandStride;
					const uint64_t alphaCommandOffset = opaqueCommandOffset * 2u;
					opaqueDraw = rhi::DrawIndirectCountDesc{
						.argsBuffer = indirectBuffer,
						.argsOffset = opaqueCommandOffset,
						.countBuffer = countBuffer,
						.countBufferOffset = offsetof(shaderio::GPUCullDrawCounts, opaqueCount),
						.maxDrawCount = currentIndirectObjectCount,
						.stride = indirectCommandStride,
					};
#ifdef MGIP_OPAQUE_PROBE
					if (opaque_probe::selection() == opaque_probe::splitSweep && !visibility.opaqueOrder.isNull())
					{
						opaqueDraw.countBufferOffset += sizeof(shaderio::GPUCullDrawCounts);
						if (frame_trace::trace)
							std::fprintf(frame_trace::trace, "split_mode %llu %u\n",
							             static_cast<unsigned long long>(context.frameNumber),
							             opaque_probe::splitMode(context.frameNumber));
					}
#endif
					alphaDraw = rhi::DrawIndirectCountDesc{
						.argsBuffer = indirectBuffer,
						.argsOffset = alphaCommandOffset,
						.countBuffer = countBuffer,
						.countBufferOffset = offsetof(shaderio::GPUCullDrawCounts, alphaTestCount),
						.maxDrawCount = currentIndirectObjectCount,
						.stride = indirectCommandStride,
					};
					if (!resolveOpaque) context.commandBuffer->prepareIndexedIndirectCount(rhi::PrepareIndexedIndirectCountDesc{
						.draw = opaqueDraw,
						.indexBuffer = indexBuffer,
						.indexBufferOffset = 0,
						.indexFormat = view.indexFormat,
						.topology = rhi::PrimitiveTopology::triangleList,
					});
					context.commandBuffer->prepareIndexedIndirectCount(rhi::PrepareIndexedIndirectCountDesc{
						.draw = alphaDraw,
						.indexBuffer = indexBuffer,
						.indexBufferOffset = 0,
						.indexFormat = view.indexFormat,
						.topology = rhi::PrimitiveTopology::triangleList,
					});
					drawReady = true;
				}
			}
		}

		const std::array<rhi::InputAttachmentDesc,4> inputs{{
            {colorTargets[0].view},{colorTargets[1].view},{colorTargets[2].view},{depthTarget.view}}};
        if(next) {
            colorTargets.back()=colorTargets[2];
#ifdef MGIP_TILE_DEFERRED
            colorTargets[3]=colorTargets[2];
            colorTargets[3].view=frameTargets->temporal.velocityView;
#endif
            for(unsigned i=0;i<kPackedGBufferTargetCount;++i)
                colorTargets[i].storeOp=rhi::StoreOp::dontCare;
            colorTargets.back().view=frameTargets->surface.sceneColorHdrView;
            colorTargets.back().loadOp=next->localOutputLoadOp(context);
            colorTargets.back().clearColor={0,0,0,1};
        }
        rhi::RenderPassDesc passDesc{
			.renderArea = {{0, 0}, extent},
			.colorTargets = std::span(colorTargets).first(kPackedGBufferTargetCount + (next ? localOutputCount : 0)),
			.depthTarget = &depthTarget,
		};
		if(next) {
            passDesc.enableLocalRead=true;
            passDesc.inputAttachments=inputs;
        }
        rhi::CapabilityReport support{};
        support.tileLocalRead = m_bindings.localReadSupported;
        RenderScope scope(*context.commandBuffer, passDesc,support);
		const auto drawPhase = [&](rhi::RenderEncoder& encoder, bool alphaTest)
		{
			auto* enc = &encoder;
			enc->setViewport(rhi::Viewport{
				0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f, 1.0f
			});
			enc->setScissor(rhi::Rect2D{{0, 0}, extent});
#ifdef DEMO_HAS_TVB2
            if (tvb && !alphaTest)
            {
                tvb->resolve(encoder,bindings.materialArgumentTable);
                return;
            }
#endif
			if (drawReady)
			{
				auto pipeline = alphaTest ? view.alphaTestMDIPipeline : view.opaqueMDIPipeline;
#ifdef MGIP_FIXED_WORLD_MDI
                const bool fixed = useCurrentRawStream && context.params->fixedWorldMDI;
                if (fixed) pipeline = view.fixedWorldMDI[alphaTest ? 1 : 0];
#ifdef MGIP_FRAME_TRACE
                if (!alphaTest && frame_trace::trace)
                    std::fprintf(frame_trace::trace, "fixed_world %llu %u\n",
                        static_cast<unsigned long long>(context.frameNumber), unsigned(fixed));
#endif
#endif
#ifdef MGIP_OPAQUE_PROBE
                if (!alphaTest && !view.geometryProbes.empty() && !view.geometryProbes.front().isNull())
                {
                    // Reverse adjacent blocks to balance order and sample all jitter phases.
                    const auto count = view.geometryProbes.size();
                    const auto slot = opaque_probe::slot(context.frameNumber, count);
                    pipeline = view.geometryProbes[slot];
                    if (frame_trace::trace)
                        std::fprintf(frame_trace::trace, "geometry_probe %llu %zu\n",
                                     static_cast<unsigned long long>(context.frameNumber), size_t(slot));
                }
#endif
				enc->setPipeline(pipeline);
				enc->bindVertexBuffer(0, vertexBuffer, 0);
				enc->bindIndexBuffer(indexBuffer, 0, view.indexFormat);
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
				DrawStreamRecorder::recordIndexedIndirectCount(*enc, alphaTest ? alphaDraw : opaqueDraw);
				if (context.recordingStats)
					context.recordingStats->gbufferIndirectLimit = currentIndirectObjectCount;
			}
		};
        const bool countFragments = next && !context.fragmentCounterPool.isNull();
        const bool detailed = next && !context.workloadPool.isNull();
        const auto measure = [&](rhi::RenderEncoder& enc, TileQuery index, auto record) {
            if (detailed) enc.beginPipelineStatistics(context.workloadPool, context.tileQueryBase + index);
            record();
            if (detailed) enc.endPipelineStatistics();
        };
        scope.phase([&](rhi::RenderEncoder& encoder) {
            if (countFragments) encoder.beginPipelineStatistics(context.fragmentCounterPool, 2 * context.passIndex);
            measure(encoder, opaqueMdi, [&] { drawPhase(encoder, false); });
        });
		scope.phase([&](rhi::RenderEncoder& encoder) {
            measure(encoder, alphaMdi, [&] { drawPhase(encoder, true); });
#if defined(MGIP_TILE_DEFERRED) && defined(MGIP_RASTER_LOD)
            if (grass) measure(encoder, grassSurface, [&] { grass->resolve(encoder); });
#endif
        });
		if(next) scope.phase([&](rhi::RenderEncoder& enc){
            if (countFragments) enc.endPipelineStatistics();
            enc.nextLocalPhase(context.phaseTimingPool, context.phaseTimingBase + context.passIndex);
            if (countFragments) enc.beginPipelineStatistics(context.fragmentCounterPool, 2 * context.passIndex + 1);
            measure(enc, localLighting, [&] { next->recordLocal(context, enc); });
            if (countFragments) enc.endPipelineStatistics();
        });
        scope.end();
		// Geometry MRTs and reverse-Z depth are cleared even for an empty draw list.
		context.produced();


		context.commandBuffer->endEvent();
	}
} // namespace demo
