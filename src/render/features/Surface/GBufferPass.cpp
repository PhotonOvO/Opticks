#include "GBufferPass.h"
#ifdef DEMO_FRONTIER_VB2
#include "../../resources/FrontierVisibility.h"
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
#include <cstdio>
#include <cstdlib>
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
				rhi::StageFlags::commandInput, rhi::HazardFlags::drawArguments).optional(),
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

		std::array<rhi::RenderTargetDesc, kPackedGBufferTargetCount + 1> colorTargets{};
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
		// The uncompressed partition keeps the original draw order. The N and
		// 2N partitions hold compacted opaque and masked draws. Transparency
		// uses the separately sorted visibility-patch path.
		const bool useCurrentRawStream = currentRawCullingProduced;
		if (m_bindings.recordRawVisibilitySource)
		{
			m_bindings.recordRawVisibilitySource(useCurrentRawStream, currentIndirectObjectCount);
		}

        bool resolveOpaque = false;
#ifdef DEMO_FRONTIER_VB2
        FrontierVisibility* frontier = nullptr;
        FrontierVisibility* hardware = nullptr;
        rhi::DrawIndirectDesc stableDraw{};
        // A visibility word holds a 32-bit reverse depth and a nonzero 32-bit
        // triangle ID. Fall back to MDI before an ID could wrap to a different draw.
        const bool fitsId = currentIndirectObjectCount != 0 &&
            (!context.params->debugOptions.frontierCompact || currentIndirectObjectCount < 0xffffffu) &&
            view.maxTrianglesPerCommand <= UINT32_MAX / 2u / currentIndirectObjectCount;
        const bool fixedFunction=view.hardwareSurfaceDevice!=nullptr;
        auto* device=fixedFunction?view.hardwareSurfaceDevice:view.visibilityDevice;
        if (device && fitsId && currentRawCullingProduced && context.cameraAllocValid)
        {
            const uint32_t stride = device->getBackendInfo().type == rhi::BackendType::metal ? 20u : 24u;
            if (next || visibility.indirectCommandStride != stride)
                throw std::runtime_error("Unsupported Frontier VB2 draw layout");
            if (m_visibilitySlots.size() <= context.frameIndex)
                m_visibilitySlots.resize(context.frameIndex + 1);
            auto& slot = m_visibilitySlots[context.frameIndex];
            if (!slot || !slot->fits(extent, view.materialLayout, context.params->debugOptions.frontierMaterials,fixedFunction))
            {
                auto fresh = std::make_shared<FrontierVisibility>(*device);
                fresh->init(extent, view.materialLayout, view.colors, view.depth, false, context.params->debugOptions.frontierMaterials,fixedFunction);
                slot = std::move(fresh);
            }
            if(fixedFunction) hardware=slot.get();
            else frontier=slot.get();
            asyncVisibility = slot->record(*context.commandBuffer, context.params->cameraUniforms->viewProjection,
                currentIndirectObjectCount, bindings.materialArgumentTable, {view.vertexBuffer, view.indexBuffer,
                currentRawIndirectBuffer, currentRawCountBuffer, view.drawData}, {}, 0,
                glm::vec4(context.params->debugOptions.frontierObjectMotion ? 1.f : 0.f,
                          context.params->debugOptions.frontierCompact ? 1.f : 0.f,1,0),
                context.params->cameraUniforms->prevUnjitteredViewProjection);
            if(context.params->debugOptions.frontierCompact){
                frontierSurface=frontier->surfaceBuffer();
                // Velocity still consumes the motion correction in target 1.
                // The ray integrator reads base and emission from the cache.
                colorTargets[0].storeOp=colorTargets[2].storeOp=rhi::StoreOp::dontCare;
            }
            resolveOpaque = !fixedFunction;
        }
#endif
#ifdef DEMO_HAS_TVB2
        auto* tvb = !resolveOpaque && !next && useCurrentRawStream && context.cameraAllocValid
                  ? prepareTVB2(context) : nullptr;
        resolveOpaque |= tvb != nullptr;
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
					alphaDraw = rhi::DrawIndirectCountDesc{
						.argsBuffer = indirectBuffer,
						.argsOffset = alphaCommandOffset,
						.countBuffer = countBuffer,
						.countBufferOffset = offsetof(shaderio::GPUCullDrawCounts, alphaTestCount),
						.maxDrawCount = currentIndirectObjectCount,
						.stride = indirectCommandStride,
					};
#ifdef DEMO_FRONTIER_VB2
                    if (hardware || view.stableRaster) {
                        // Compaction by atomic append can reorder equal-depth
                        // draws from one frame to the next. The first partition
                        // retains GPU-selected LOD and zero instances for culled
                        // draws in scene order. Blend is handled by ForwardPass.
                        stableDraw = {.argsBuffer = indirectBuffer, .offset = 0,
                                      .drawCount = currentIndirectObjectCount, .stride = indirectCommandStride};
                        context.commandBuffer->prepareIndexedIndirect(rhi::PrepareIndexedIndirectDesc{
                            .draw = stableDraw, .indexBuffer = indexBuffer,
                            .indexFormat = rhi::IndexFormat::uint32,
                            .topology = rhi::PrimitiveTopology::triangleList,
                        });
                    } else
#endif
                    if (!resolveOpaque) context.commandBuffer->prepareIndexedIndirectCount(rhi::PrepareIndexedIndirectCountDesc{
						.draw = opaqueDraw,
						.indexBuffer = indexBuffer,
						.indexBufferOffset = 0,
						.indexFormat = rhi::IndexFormat::uint32,
						.topology = rhi::PrimitiveTopology::triangleList,
					});
#ifdef DEMO_FRONTIER_VB2
                    if (!frontier && !hardware && !view.stableRaster)
#endif
					context.commandBuffer->prepareIndexedIndirectCount(rhi::PrepareIndexedIndirectCountDesc{
						.draw = alphaDraw,
						.indexBuffer = indexBuffer,
						.indexBufferOffset = 0,
						.indexFormat = rhi::IndexFormat::uint32,
						.topology = rhi::PrimitiveTopology::triangleList,
					});
					drawReady = true;
				}
			}
		}

		const std::array<rhi::InputAttachmentDesc,4> inputs{{
            {colorTargets[0].view},{colorTargets[1].view},{colorTargets[2].view},{depthTarget.view}}};
        if(next) {
            colorTargets[3]=colorTargets[2];
            for(unsigned i=0;i<kPackedGBufferTargetCount;++i)
                colorTargets[i].storeOp=rhi::StoreOp::dontCare;
            colorTargets[3].view=frameTargets->surface.sceneColorHdrView;
            colorTargets[3].clearColor={0,0,0,1};
        }
        rhi::RenderPassDesc passDesc{
			.renderArea = {{0, 0}, extent},
			.colorTargets = std::span(colorTargets).first(kPackedGBufferTargetCount + (next ? 1 : 0)),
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
#ifdef DEMO_FRONTIER_VB2
            if(hardware && drawReady){
                if(alphaTest) return; // Both opaque and masked are in stableDraw.
                if(std::getenv("MGIP_FRONTIER_STATS"))
                    std::fprintf(stderr,"[FrontierSurface] coverage=hardware attributes=triangle draws=%u\n",
                                 currentIndirectObjectCount);
                hardware->bindHardware(encoder,bindings.materialArgumentTable);
                enc->bindIndexBuffer(indexBuffer,0,rhi::IndexFormat::uint32);
                DrawStreamRecorder::recordIndexedIndirect(*enc,stableDraw);
                if(context.recordingStats)context.recordingStats->gbufferIndirectLimit=currentIndirectObjectCount;
                return;
            }
            if (frontier)
            {
                if (!alphaTest)
                {
                    if(std::getenv("MGIP_FRONTIER_STATS"))
                        std::fprintf(stderr,"[FrontierSurface] coverage=compute attributes=%s draws=%u tile_ids=%u scratch_bytes=%llu\n",
                                     frontierSurface.isValid()?"binned":"triangle",currentIndirectObjectCount,
                                     frontier->triangleBinLimit(),static_cast<unsigned long long>(frontier->scratchBytes()));
                    frontier->shade(encoder, bindings.materialArgumentTable);
                    frontierVisibilityRecorded = true;
                }
                return;
            }
#endif
#ifdef DEMO_HAS_TVB2
            if (tvb && !alphaTest)
            {
                tvb->resolve(encoder,bindings.materialArgumentTable);
                return;
            }
#endif
			if (drawReady)
			{
#ifdef DEMO_FRONTIER_VB2
                if (view.stableRaster) {
                    // One ordered stream includes both solid and cutout
                    // materials. The masked pipeline checks each draw's mode.
                    if (alphaTest) return;
                    alphaTest = true;
                    if (std::getenv("MGIP_FRONTIER_STATS"))
                        std::fprintf(stderr,"[FrontierSurface] coverage=hardware attributes=mdi draws=%u\n",
                                     currentIndirectObjectCount);
                }
#endif
				enc->setPipeline(alphaTest ? view.alphaTestMDIPipeline : view.opaqueMDIPipeline);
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
#ifdef DEMO_FRONTIER_VB2
                if (view.stableRaster)
                    DrawStreamRecorder::recordIndexedIndirect(*enc, stableDraw);
                else
#endif
                    DrawStreamRecorder::recordIndexedIndirectCount(*enc, alphaTest ? alphaDraw : opaqueDraw);
				if (context.recordingStats)
					context.recordingStats->gbufferIndirectLimit = currentIndirectObjectCount;
			}
		};
		const bool countFragments = next && !context.fragmentCounterPool.isNull();
        scope.phase([&](rhi::RenderEncoder& encoder) {
            if (countFragments) encoder.beginFragmentInvocations(context.fragmentCounterPool, 2 * context.passIndex);
            drawPhase(encoder, false);
        });
		scope.phase([&](rhi::RenderEncoder& encoder) { drawPhase(encoder, true); });
		if(next) scope.phase([&](rhi::RenderEncoder& enc){
            if (countFragments) enc.endFragmentInvocations();
            enc.nextLocalPhase(context.phaseTimingPool, context.phaseTimingBase + context.passIndex);
            if (countFragments) enc.beginFragmentInvocations(context.fragmentCounterPool, 2 * context.passIndex + 1);
            next->recordLocal(context, enc);
            if (countFragments) enc.endFragmentInvocations();
        });
        scope.end();
#ifdef DEMO_FRONTIER_VB2
        if (frontier)
        {
            using State = rhi::ResourceState;
            const rhi::BufferBarrier restore[] = {
                {currentRawIndirectBuffer, State::ShaderRead, State::IndirectArgument},
                {currentRawCountBuffer, State::ShaderRead, State::IndirectArgument}};
            context.commandBuffer->resourceBarrier({}, restore);
            if(frontierSurface.isValid()){
                const rhi::BufferBarrier publish{frontierSurface,State::ShaderWrite,State::ShaderRead};
                context.commandBuffer->resourceBarrier({},std::span{&publish,1});
            }
        }
#endif
		// All MRTs and reverse-Z depth were cleared even for an empty draw list.
		context.produced();


		context.commandBuffer->endEvent();
	}
} // namespace demo
