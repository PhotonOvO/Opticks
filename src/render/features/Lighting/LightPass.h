#pragma once

#include "../../graph/LocalPhase.h"

namespace demo
{
	class LightPass : public LocalReadPhase
	{
	public:
		struct Bindings
		{
			PipelineHandle lightPipeline{};
		};

		LightPass() = default;
		explicit LightPass(Bindings bindings);
		void setBindings(Bindings bindings) { m_bindings = bindings; }

		[[nodiscard]] const char* getName() const override { return "LightPass"; }
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		[[nodiscard]] bool shouldRecord(const PassContext& context) const override;
		void execute(const PassContext& context) const override;
        rhi::LoadOp localOutputLoadOp(const PassContext&) const override;
        void recordLocal(const PassContext& context, rhi::RenderEncoder& encoder) const override
        {
            recordLighting(context, &encoder);
        }
        void recordLighting(const PassContext&,rhi::RenderEncoder*) const;

	private:
		Bindings m_bindings{};
	};
} // namespace demo
