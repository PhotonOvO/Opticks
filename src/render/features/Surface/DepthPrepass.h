#pragma once

#include "../../graph/Pass.h"
#include "../../graph/PassBindings.h"

#include <cstdint>
#include <functional>
#include <utility>

namespace demo
{
	struct MeshRecord;

	class DepthPrepass : public ComputePassNode
	{
	private:
		const VisibilityFrameData* m_visibility{};
	public:
		void setFrameInputs(const VisibilityFrameData* visibility) noexcept
		{
			m_visibility = visibility;
		}

	public:
		struct Bindings
		{
			DepthPrepassView view{};
			std::function<void(bool usedPreviousFrameIndirect,
			                   bool usedSortedBootstrap,
			                   uint32_t previousObjectCount,
			                   uint32_t opaqueMaxDrawCount,
			                   uint32_t alphaMaxDrawCount)>
				recordVisibilitySource{};
		};

		DepthPrepass() = default;
		explicit DepthPrepass(Bindings bindings);
		void setBindings(Bindings bindings) { m_bindings = std::move(bindings); }
		void setView(DepthPrepassView view) { m_bindings.view = view; }

		[[nodiscard]] const char* getName() const override { return "DepthPrepass"; }
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		[[nodiscard]] bool shouldRecord(const PassContext& context) const override;
		void execute(const PassContext& context) const override;

	private:
		Bindings m_bindings{};
	};
} // namespace demo
