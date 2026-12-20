#pragma once

#include "../../graph/Pass.h"
#include "../../graph/PassBindings.h"

namespace demo
{
	class AOPass final : public ComputePassNode
	{
	private:
		const FeatureSchedule* m_rtSchedule{};
	public:
		void setFrameInputs(const FeatureSchedule* rtSchedule) noexcept
		{
			m_rtSchedule = rtSchedule;
		}

	public:
		using Bindings = ScreenSpaceEffectView;

		AOPass() = default;
		explicit AOPass(Bindings bindings);
		void setBindings(Bindings bindings) { m_bindings = bindings; }

		[[nodiscard]] const char* getName() const override { return "AOPass"; }
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		void execute(const PassContext& context) const override;

	private:
		[[nodiscard]] rhi::TextureHandle getAODenoisedImageHandle() const noexcept
		{
			return m_bindings.denoisedImage;
		}

		Bindings m_bindings{};
	};
} // namespace demo
