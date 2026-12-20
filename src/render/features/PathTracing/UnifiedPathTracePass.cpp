#include "UnifiedPathTracePass.h"
#include <stdexcept>

namespace demo
{
	PassNode::HandleSlice<PassResourceDependency> UnifiedPathTracePass::getDependencies() const
	{
		static const auto output = PassResourceDependency::texture(kPassSceneColorHdrHandle,
				ResourceAccess::write, rhi::StageFlags::transfer, rhi::HazardFlags::textureWrites,
				rhi::ResourceState::TransferDst).required();
		return {&output, 1};
	}

	void UnifiedPathTracePass::execute(const PassContext& context) const
	{
		if (!recordReference) throw std::logic_error("Missing reference recorder");
		recordReference(context);
		context.produced();
	}
}
