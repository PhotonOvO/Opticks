#pragma once

#include "../../graph/Pass.h"

namespace demo
{
	// A313: no the renderer pointer. Every input this pass needs is an explicit
	// frame input (VisibilityFrameData through setFrameInputs) or the pass parameters.
	class CullingPass : public ComputePassNode
	{
	private:
		const VisibilityFrameData* m_visibility{};
	public:
		void setFrameInputs(const VisibilityFrameData* visibility) noexcept
		{
			m_visibility = visibility;
		}

	public:
		CullingPass() = default;

		[[nodiscard]] const char* getName() const override { return "Culling"; }
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		[[nodiscard]] bool shouldRecord(const PassContext& context) const override;
		void execute(const PassContext& context) const override;
	};
} // namespace demo
