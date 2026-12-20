#pragma once

#include "../../graph/Pass.h"
#include "../../graph/PassBindings.h"

namespace demo
{
	// Records the bitonic visibility-sort compute dispatches for the current frame.
	// Shared by VisibilitySortPass so the recording logic lives in the
	// pass layer without depending on the renderer.
	void recordVisibilitySort(const PassContext& context, const VisibilitySortDispatch& sort);

	class VisibilitySortPass : public ComputePassNode
	{
	public:
		using Bindings = VisibilitySortDispatch;

		VisibilitySortPass() = default;
		explicit VisibilitySortPass(Bindings bindings);
		void setBindings(Bindings bindings) { m_bindings = bindings; }

		[[nodiscard]] const char* getName() const override { return "VisibilitySortPass"; }
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		void execute(const PassContext& context) const override;

	private:
		Bindings m_bindings{};
	};
} // namespace demo
