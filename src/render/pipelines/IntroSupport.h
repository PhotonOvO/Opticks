#pragma once
#include "../renderer/RendererSettings.h"
#include "IntroHybridPipeline.h"

namespace demo
{
	// A reference image must never be silently replaced with a raster image.
	[[nodiscard]] inline const char* unsupportedIntroPass(const IntroFrameSchedule& schedule,
	                                                    const RendererSupport& support) noexcept
	{
		if (schedule.mode == IntroMode::Reference && (!supportsPath(support.type, RenderPath::pathTracing) || !support.reference))
			return "Reference path tracing unavailable";
		if (schedule.runs(IntroPass::RTGI) && !support.rtgi) return "RTGI unavailable";
		if (schedule.runs(IntroPass::RTReflections) && !support.reflections) return "RT reflections unavailable";
		if (schedule.runs(IntroPass::DirectLighting) && !support.directLighting) return "RT direct lighting unavailable";
		if (schedule.runs(IntroPass::RTAO) && !support.rayTracedAO) return "RTAO unavailable";
		if (schedule.runs(IntroPass::UnifiedIndirect) && !support.unifiedIndirect) return "Unified indirect unavailable";
		return nullptr;
	}
}
