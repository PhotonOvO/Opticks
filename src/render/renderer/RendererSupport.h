#pragma once
#include "../../rhi/RHIBackend.h"

namespace demo
{
	enum class RendererType : uint8_t { frontier = 1, mobile, hmobile, automatic };

	struct RendererSupport
	{
		RendererType type{RendererType::automatic};
		rhi::BackendType backend{};
		bool initialized{};
		bool apiRayQuery{};
		bool probeGI{};
		bool rtgi{};
		bool reflections{};
		bool rayTracedAO{};
		bool directLighting{};
		bool reference{};
        bool frontierHybrid{};
		bool unifiedIndirect{};
		bool temporalUpscaling{};
		const char* diagnostic{""};
	};
}
