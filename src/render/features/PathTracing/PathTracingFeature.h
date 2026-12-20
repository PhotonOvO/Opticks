#pragma once
#include "UnifiedPathTracePass.h"
#include "../../graph/PassExecutor.h"

namespace demo
{
	struct PathTracingFeature
	{
		UnifiedPathTracePass referencePass;
		void schedule(PassExecutor& graph) { graph.addPass(referencePass); }
	};
}
