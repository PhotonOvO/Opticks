#pragma once

#include "../../graph/Pass.h"
#include "../../graph/PassBindings.h"

namespace demo
{
	class BloomDownsamplePass : public RenderPassNode
	{
	public:
		using Bindings = BloomDownsamplePassBindings;

		BloomDownsamplePass() = default;
		explicit BloomDownsamplePass(Bindings bindings);
		void setBindings(Bindings bindings) { m_bindings = bindings; }
		void setTemporalView(PostProcessTemporalView temporal) { m_bindings.temporal = temporal; }

		[[nodiscard]] const char* getName() const override { return "BloomDownsample"; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		void execute(const PassContext& context) const override;

	private:
		Bindings m_bindings{};
	};
} // namespace demo
