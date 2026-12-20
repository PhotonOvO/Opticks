#pragma once

#include "../../graph/Pass.h"
#include "../../graph/PassBindings.h"

#include <functional>
#include <utility>

namespace demo
{
	class TAAResolvePass final : public RenderPassNode
	{
	public:
		struct Bindings
		{
			TAAResolveView view{};
			std::function<void()> onHistoryWritten{};
			std::function<void(bool)> setMetalFxHistoryValid{};
		};

		TAAResolvePass() = default;
		explicit TAAResolvePass(Bindings bindings);
		void setBindings(Bindings bindings) { m_bindings = std::move(bindings); }
		void setView(TAAResolveView view) { m_bindings.view = view; }

		[[nodiscard]] const char* getName() const override { return "TAAResolvePass"; }
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		[[nodiscard]] bool shouldRecord(const PassContext& context) const override;
		void execute(const PassContext& context) const override;

	private:
		Bindings m_bindings{};
		// One-shot consecutive-frame diff of the temporal output (objective jitter metric).
		mutable rhi::BufferHandle m_diffBufA{};
		mutable rhi::BufferHandle m_diffBufB{};
		mutable uint32_t m_diffStage{0};
		void maybeRecordTemporalDiff(const PassContext& context, rhi::TextureHandle output) const;
	};
} // namespace demo
