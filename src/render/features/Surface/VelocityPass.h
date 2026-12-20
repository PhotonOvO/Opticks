#pragma once

#include "../../graph/Pass.h"

namespace demo
{
	namespace rhi
	{
		class Device;
	}

	class VelocityPass final : public RenderPassNode
	{
	public:
		struct Bindings
		{
			rhi::Device* device{nullptr};
			PipelineHandle velocityPipeline{};
		};

		VelocityPass() = default;
		explicit VelocityPass(Bindings bindings);
		void setBindings(Bindings bindings) { m_bindings = bindings; }

		[[nodiscard]] const char* getName() const override { return "VelocityPass"; }
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		[[nodiscard]] bool shouldRecord(const PassContext& context) const override;
		void execute(const PassContext& context) const override;

	private:
		Bindings m_bindings{};
		mutable rhi::BufferHandle m_velBuf{};
		mutable uint64_t m_velPendingFrame{0};
		mutable bool m_velDone{false};
		void maybeReadbackVelocity(const PassContext& context, rhi::TextureHandle velTex, rhi::Extent2D ext) const;
	};
} // namespace demo
