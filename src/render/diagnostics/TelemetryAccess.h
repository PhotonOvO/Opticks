#pragma once
#include "../frame/FrameOperations.h"
#include "../renderer/RendererCapabilities.h"

namespace demo
{
#if !defined(__ANDROID__)
	class SessionTelemetry final : public ITelemetry
	{
		FrameSubmission& m_submissionService;
		CullingStreams& m_visibilityService;
		PassGenerations& plans;
		FramePolicy& policy;
		const GeometryFeature& geometry;
		const RendererRuntimeStats& stats;

	public:
		SessionTelemetry(FrameSubmission& submission, CullingStreams& visibility, PassGenerations& graphs, FramePolicy& framePolicy,
		                const GeometryFeature& meshes, const RendererRuntimeStats& counters)
			: m_submissionService(submission), m_visibilityService(visibility), plans(graphs), policy(framePolicy), geometry(meshes), stats(counters) {}

		const shaderio::GPUCullStats& getLastGPUCullingStats() const override
		{ return m_visibilityService.getLastGPUCullingStats(); }

		bool isGPUCullingStatsValid() const override
		{ return m_visibilityService.isGPUCullingStatsValid(); }

		bool readCullingStats(rhi::SubmissionToken token, shaderio::GPUCullStats& output) const override
		{ return m_visibilityService.readCullingStats(token, output); }

		RuntimeProfileSnapshot getRuntimeProfileSnapshot() const override
		{ return plans.profiler().snapshot(); }

		rhi::RHIHotPathCounters getRhiHotPathCounters() const noexcept override
		{ return m_submissionService.getRhiHotPathCounters(); }

		HybridTelemetrySnapshot getHybridTelemetrySnapshot() const noexcept override
		{ return policy.hybridTelemetry.snapshot(); }

		const RTSubstituteCounters& getSubstituteCounters() const noexcept override
		{ return policy.substituteCounters; }

		void resetSubstituteCounters() noexcept override
		{ policy.substituteCounters = {}; }

		void resetRhiHotPathCounters() noexcept override
		{ m_submissionService.resetRhiHotPathCounters(); }

		uint32_t frameSlotCount() const override { return m_submissionService.getFrameResourceCount(); }
		VisibilityDiagnostics visibilityDiagnostics() const override
		{ return m_visibilityService.getVisibilityDiagnostics(); }

		RendererRuntimeStats getRendererRuntimeStats() const override
		{ return stats; }

		bool isExperimentalMeshletPathEnabled() const override
		{ return geometry.enableExperimentalMeshletPath; }

		RayScheduler::ReflectionTileStats getReflectionTileStats() const override
		{ return policy.rayScheduler.getLastReflectionTileStats(); }
	};

#endif
}
