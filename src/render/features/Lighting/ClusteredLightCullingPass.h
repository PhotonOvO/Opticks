#pragma once

#include "../../graph/Pass.h"

namespace demo
{
	class ClusteredLightCullingPass : public ComputePassNode
	{
	public:
		struct Bindings
		{
			PipelineHandle pipeline{};
			rhi::ArgumentTableHandle coarseCullingArgumentTable{};
			rhi::BufferHandle clusterStatsBuffer{};
			rhi::BufferHandle clusterStatsReadbackBuffer{};
		};

		ClusteredLightCullingPass() = default;
		explicit ClusteredLightCullingPass(Bindings bindings);
		void setBindings(Bindings bindings) { m_bindings = bindings; }

		[[nodiscard]] const char* getName() const override { return "ClusteredLightCulling"; }
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		void execute(const PassContext& context) const override;

	private:
		Bindings m_bindings{};
	};
} // namespace demo
