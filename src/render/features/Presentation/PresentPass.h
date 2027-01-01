#pragma once

#include "../../graph/Pass.h"

#include <functional>

namespace demo
{
	struct Presentation;

	class PresentPass : public RenderPassNode
	{
	public:
		struct Bindings
		{
			const Presentation* presentation{nullptr};
			std::function<rhi::Extent2D()> getSwapchainExtent{};
			std::function<rhi::TextureHandle()> getSourceTexture{};
		};

		explicit PresentPass(Bindings bindings);

		[[nodiscard]] const char* getName() const override { return "Present"; }
#ifdef MGIP_DIRECT_PRESENT
		[[nodiscard]] bool shouldRecord(const PassContext& context) const override;
#endif
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		void execute(const PassContext& context) const override;

	private:
		Bindings m_bindings{};
	};
} // namespace demo
