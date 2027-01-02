#include "LightPass.h"

#include "../../resources/ArgumentTables.h"
#include "../../graph/PassBindings.h"
#include "../../graph/FullscreenLoad.h"
#include "../../renderer/RenderTypes.h"
#include "../../../../shaders/shader_io.h"

#include <array>
#include <span>

namespace demo
{
	LightPass::LightPass(Bindings bindings)
		: m_bindings(bindings)
	{
	}

	PassNode::HandleSlice<PassResourceDependency> LightPass::getDependencies() const
	{
		static const std::array<PassResourceDependency, 14> dependencies = {
			PassResourceDependency::texture(kPassGBuffer0Handle, ResourceAccess::read, rhi::StageFlags::fragmentShader, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ShaderRead).required(),
			PassResourceDependency::texture(kPassGBuffer1Handle, ResourceAccess::read, rhi::StageFlags::fragmentShader, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ShaderRead).required(),
			PassResourceDependency::texture(kPassGBuffer2Handle, ResourceAccess::read, rhi::StageFlags::fragmentShader, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ShaderRead).required(),
			PassResourceDependency::texture(kPassSceneDepthHandle, ResourceAccess::read, rhi::StageFlags::fragmentShader, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ShaderRead).required(),
			PassResourceDependency::texture(kPassCSMShadowHandle, ResourceAccess::read, rhi::StageFlags::fragmentShader, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ShaderRead).optional(),
			PassResourceDependency::buffer(kPassPointLightBufferHandle, ResourceAccess::read,
			                               rhi::StageFlags::fragmentShader, rhi::HazardFlags::bufferWrites).optional(),
			PassResourceDependency::buffer(kPassPointLightCoarseBoundsHandle, ResourceAccess::read,
			                               rhi::StageFlags::fragmentShader, rhi::HazardFlags::bufferWrites).optional(),
			PassResourceDependency::buffer(kPassLightCoarseCullingUniformHandle, ResourceAccess::read,
			                               rhi::StageFlags::fragmentShader, rhi::HazardFlags::bufferWrites).optional(),
			// Screen-space AO/SSR outputs arrive here from their compute passes in General; the
			// lighting texture array binds them as sampled images, which requires ShaderRead.
			PassResourceDependency::buffer(kPassClusteredLightUniformHandle, ResourceAccess::read,
				rhi::StageFlags::fragmentShader, rhi::HazardFlags::bufferWrites).optional(),
			PassResourceDependency::buffer(kPassClusterLightCountsHandle, ResourceAccess::read,
				rhi::StageFlags::fragmentShader, rhi::HazardFlags::bufferWrites).optional(),
			PassResourceDependency::buffer(kPassClusterLightIndicesHandle, ResourceAccess::read,
				rhi::StageFlags::fragmentShader, rhi::HazardFlags::bufferWrites).optional(),
			PassResourceDependency::texture(kPassAODenoisedHandle, ResourceAccess::read,
			                                rhi::StageFlags::fragmentShader, rhi::HazardFlags::textureWrites, rhi::ResourceState::ShaderRead).optional(),
			PassResourceDependency::texture(kPassSSRDenoisedHandle, ResourceAccess::read,
			                                rhi::StageFlags::fragmentShader, rhi::HazardFlags::textureWrites, rhi::ResourceState::ShaderRead).optional(),
			PassResourceDependency::texture(kPassSceneColorHdrHandle, ResourceAccess::write,
			                                rhi::StageFlags::rasterColorOut, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ColorAttachment).required(),
		};
		return {dependencies.data(), static_cast<uint32_t>(dependencies.size())};
	}

	bool LightPass::shouldRecord(const PassContext& context) const
	{
		return context.commandBuffer && context.transientAllocator && context.passBindings && context.params
			&& context.params->frameTargets && !context.params->frameTargets->surface.sceneColorHdrView.isNull();
	}

	void LightPass::execute(const PassContext& context) const
	{
		if (context.commandBuffer == nullptr
			|| context.transientAllocator == nullptr || context.passBindings == nullptr)
		{
			return;
		}

		context.commandBuffer->beginEvent("LightPass");

		const RenderFrameTargets* frameTargets = context.params != nullptr ? context.params->frameTargets : nullptr;
		if (frameTargets == nullptr || frameTargets->surface.sceneColorHdrView.isNull())
		{
			context.commandBuffer->endEvent();
			return;
		}

		rhi::TextureViewHandle outputViewHandle = frameTargets->surface.sceneColorHdrView;
		const rhi::Extent2D extent = frameTargets->surface.sceneDepthExtent;

		rhi::RenderTargetDesc colorTarget{
			.texture = {},
			.view = outputViewHandle,
			.state = rhi::ResourceState::ColorAttachment,
			.loadOp = rhi::LoadOp::clear,
			.storeOp = rhi::StoreOp::store,
			.clearColor = {0.0f, 0.0f, 0.0f, 1.0f},
		};

		const rhi::RenderPassDesc passDesc{
			.renderArea = {{0, 0}, extent},
			.colorTargets = std::span{&colorTarget, 1},
			.depthTarget = nullptr,
		};
		rhi::RenderEncoder* enc = context.commandBuffer->beginRenderPass(passDesc);
		recordLighting(context,enc);
        context.commandBuffer->endEncoding();
		context.produced();

		context.commandBuffer->endEvent();
	}
    rhi::LoadOp LightPass::localOutputLoadOp(const PassContext& context) const
    {
        // fragmentHdrMain writes the sky as well as the lit geometry.
        return fullscreenColorLoad(context.cameraAllocValid && !m_bindings.lightPipeline.isNull()
            && context.passBindings && !context.passBindings->lightingOpaqueInputArgumentTable.isNull()
            && !context.passBindings->lightingSceneArgumentTable.isNull());
    }

    void LightPass::recordLighting(const PassContext& context,rhi::RenderEncoder* enc) const
    {
        const auto extent=context.params->frameTargets->surface.sceneDepthExtent;
        enc->setViewport(rhi::Viewport{
			0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f, 1.0f
		});
		enc->setScissor(rhi::Rect2D{{0, 0}, extent});


        const PipelineHandle lightPipeline = m_bindings.lightPipeline;
		if (lightPipeline.isNull()) return;

		enc->setPipeline(lightPipeline);
		// This pass renders into sceneColorHdr, so it uses the lighting-table copy whose
		// scene-colour slot is a read-only substitute; fragmentHdrMain does not sample it.
		const rhi::ArgumentTableHandle inputTable =
			context.passBindings->lightingOpaqueInputArgumentTable;
		enc->setArgumentTable(rhi::ShaderStage::fragment, shaderio::LSetTextures, inputTable);

		if (!context.cameraAllocValid) return;

		const TransientAllocator::Allocation& cameraAlloc = context.cameraAlloc;
		// A314: the lighting-scene table is a per-frame binding, published with the frame.
		const rhi::ArgumentTableHandle sceneTable = context.passBindings->lightingSceneArgumentTable;
		if (!sceneTable.isNull())
		{
			enc->setDynamicBuffer(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, {}, cameraAlloc.offset,
			                      0);
			enc->setDynamicBuffer(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, {}, 0, 0);
			enc->setArgumentTable(rhi::ShaderStage::allGraphics, kSceneDynamicBufferTableSlot, sceneTable);
		}

		const rhi::DrawDesc triangle{.vertexCount = 3, .instanceCount = 1, .firstVertex = 0, .firstInstance = 0};
        enc->draw(triangle);
        // Diagnostic only: opaque fullscreen lighting overwrites HDR without
        // modifying the input attachments. Replay never changes geometry.
        if (context.repeatLocalLighting) enc->draw(triangle);
    }
}
