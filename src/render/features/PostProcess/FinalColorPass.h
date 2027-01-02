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
#ifdef MGIP_DIRECT_PRESENT
		// Select before the graph builds its per-frame dependency plan.
		bool selectPresentation(rhi::Extent2D extent, PipelineHandle pipeline);
		bool presentsDirectly() const noexcept { return !m_directPipeline.isNull(); }
		void bindAcquiredColor(rhi::TextureHandle image, rhi::TextureViewHandle view, rhi::PresentRotation rotation)
		{
			m_directTarget.image = image;
			m_directTarget.view = view;
			m_directRotation = rotation;
		}
#else
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
#endif
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		void execute(const PassContext& context) const override;

	private:
		Bindings m_bindings{};
#ifdef MGIP_DIRECT_PRESENT
		PostProcessTarget m_directTarget{};
		PipelineHandle m_directPipeline{};
		rhi::PresentRotation m_directRotation{rhi::PresentRotation::identity};
#endif
	};
} // namespace demo
