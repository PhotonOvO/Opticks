#pragma once

#include "../../graph/Pass.h"
#include "../../graph/PassBindings.h"

namespace demo
{
	class FinalColorPass : public RenderPassNode
	{
	private:
		const IntroFrameSchedule* m_introSchedule{};
	public:
		void setFrameInputs(const IntroFrameSchedule* introSchedule) noexcept
		{
			m_introSchedule = introSchedule;
		}

	public:
		using Bindings = PostProcessPassBindings;

		FinalColorPass() = default;
		explicit FinalColorPass(Bindings bindings);
		void setBindings(Bindings bindings) { m_bindings = bindings; }
		void setTemporalView(PostProcessTemporalView temporal) { m_bindings.temporal = temporal; }

		[[nodiscard]] const char* getName() const override { return "FinalColor"; }
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		void execute(const PassContext& context) const override;

	private:
		Bindings m_bindings{};
	};
} // namespace demo
