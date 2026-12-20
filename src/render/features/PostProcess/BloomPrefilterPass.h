#pragma once

#include "../../graph/Pass.h"
#include "../../graph/PassBindings.h"

namespace demo
{
	class BloomPrefilterPass : public RenderPassNode
	{
	public:
		using Bindings = PostProcessPassBindings;

		BloomPrefilterPass() = default;
		explicit BloomPrefilterPass(Bindings bindings);
		void setBindings(Bindings bindings) { m_bindings = bindings; }
		void setTemporalView(PostProcessTemporalView temporal) { m_bindings.temporal = temporal; }

		[[nodiscard]] const char* getName() const override { return "BloomPrefilter"; }
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		void execute(const PassContext& context) const override;

	private:
		Bindings m_bindings{};
	};
} // namespace demo
