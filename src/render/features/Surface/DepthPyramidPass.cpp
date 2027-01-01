#include "DepthPyramidPass.h"

#include "../../resources/HiZDepthPyramid.h"
#include "../../renderer/RenderTypes.h"
#include "../../draw/VisibilityFrame.h"
#include "../../draw/VisibilityResources.h"

#include <array>
#include <stdexcept>

namespace demo
{
	DepthPyramidPass::DepthPyramidPass(Bindings bindings)
		: m_bindings(bindings)
	{
	}

	PassNode::HandleSlice<PassResourceDependency> DepthPyramidPass::getDependencies() const
	{
		static const std::array<PassResourceDependency, 2> dependencies = {
			PassResourceDependency::texture(kPassSceneDepthHandle, ResourceAccess::read, rhi::StageFlags::compute, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::ShaderRead).required(),
			// The pyramid is consumed as a sampled image by GPU-driven culling, and the
			// descriptor is written with VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
			// (VulkanDevice's default for a sampled binding that is not readWrite).
			// Declaring General here left the image in a layout the descriptor was not
			// written for, which validation reports as both an imageLayout mismatch on
			// the descriptor and an oldLayout mismatch on the later barrier.
			PassResourceDependency::texture(kPassDepthPyramidHandle, ResourceAccess::write, rhi::StageFlags::compute, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::General).required(),
		};
		return {dependencies.data(), static_cast<uint32_t>(dependencies.size())};
	}

	bool DepthPyramidPass::shouldRecord(const PassContext& context) const
	{
		return context.commandBuffer && m_bindings.pyramid && m_visibility && context.params
			&& context.params->frameTargets && !context.params->frameTargets->surface.sceneDepthView.isNull();
	}

	void DepthPyramidPass::execute(const PassContext& context) const
	{
		if (m_bindings.pyramid == nullptr || context.commandBuffer == nullptr || context.params == nullptr
			|| m_visibility == nullptr)
		{
			return;
		}
		const RenderFrameTargets* frameTargets = context.params->frameTargets;
		if (frameTargets == nullptr || frameTargets->surface.sceneDepthView.isNull())
		{
			return;
		}

		context.commandBuffer->beginEvent("DepthPyramid");
		const rhi::TextureHandle sourceDepthRHI = frameTargets->surface.sceneDepthImage;
		const auto generation = m_bindings.pyramid->getGenerationCount();
		m_bindings.pyramid->generate(context.frameIndex,
		                             *context.commandBuffer,
		                             frameTargets->surface.sceneDepthExtent,
		                             frameTargets->surface.sceneDepthView,
		                             kPassSceneDepthHandle,
		                             sourceDepthRHI);

		if (generation != m_bindings.pyramid->getGenerationCount()) context.produced();
		else context.skip();

		// Publish the chain into the culling bind group and mark it bound, exactly where the
		// former renderer-side helper did it (same point in the pass graph).
		rhi::Device* device = m_bindings.device;
		const rhi::ArgumentTableHandle cullingTable = m_visibility->cullingArgumentTable;
		if (device != nullptr && !cullingTable.isNull())
		{
#if defined(MGIP_RASTER_LOD) && defined(MGIP_TILE_DEPTH)
			// Preserve the shared binding layout. Only descriptor zero is read.
			const auto chain = m_bindings.pyramid->getSampledChain();
			if (chain.isNull())
				throw std::runtime_error("Hi-Z sampled mip chain is unavailable");
			writeCullingDepthPyramidBinding(*device, cullingTable, &chain, 1u);
#else
			writeCullingDepthPyramidBinding(*device, cullingTable,
			                                m_bindings.pyramid->getMipViewsData(),
			                                m_bindings.pyramid->getMipCount());
#endif
			m_bindings.pyramid->markBoundForCulling(cullingTable, kCullingDepthPyramidBinding);
		}

		context.commandBuffer->endEvent();
	}
} // namespace demo
