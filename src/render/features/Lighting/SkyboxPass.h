#pragma once

#include "../../graph/Pass.h"

namespace demo
{
	class SkyboxPass : public RenderPassNode
	{
	public:
		struct Bindings
		{
			PipelineHandle skyboxPipeline{};
		};

		SkyboxPass() = default;
		explicit SkyboxPass(Bindings bindings);
		void setBindings(Bindings bindings) { m_bindings = bindings; }

		[[nodiscard]] const char* getName() const override { return "Skybox"; }
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		[[nodiscard]] bool shouldRecord(const PassContext& context) const override;
		void execute(const PassContext& context) const override;

	private:
		Bindings m_bindings{};
	};
} // namespace demo
