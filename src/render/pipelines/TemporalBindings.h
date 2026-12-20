#pragma once
#include "../gpu_scene/GPUScene.h"
#include "../renderer/RendererGraph.h"
#include "../frame/FrameSubmission.h"
#include "../resources/PipelineResources.h"
#include "../graph/PassGenerations.h"
#include "../draw/VisibilityFrame.h"
#include "../features/RTScene/RTSceneFeature.h"
#include "../features/Geometry/VisibilitySortFeature.h"
#include "../gpu_scene/SceneUploadState.h"
#include "../gpu_scene/SceneDrawIndex.h"
#include "../features/HybridRT/FurnaceResources.h"

namespace demo
{
	// Addresses are stable for the session. Destroy the graph before its pass owners,
	// and all features before their device.
	struct RayResources final
	{
		RTSceneFeature scene;
		HybridRTFeature passes;
	};

	struct TemporalBindings final
	{
		ReconstructionFeature& m_reconstructionFeature;
		PostProcessFeature& m_postProcessFeature;
		LightingFeature& m_lightingFeature;
		FrameSubmission& m_submission;
		SceneTargetAccess& m_sceneTargets;
		void syncPostProcessTemporalBindings();
		void syncPostProcessPassBindings(uint32_t frameIndex);
		[[nodiscard]] PipelineHandle getTAAResolvePipelineHandle() const
		{
			// Bloom/Final use this handle as the current-frame TAA source gate.
			// Do not expose the history-writing pipeline until the resolve draw has
			// actually been recorded for this frame.
			return m_reconstructionFeature.history.frame.taaHistoryWrittenThisFrame ? m_reconstructionFeature.tAAResolvePipeline : PipelineHandle{};
		}
		[[nodiscard]] rhi::ArgumentTableHandle getTAAResolveInputArgumentTable(uint32_t frameIndex) const
		{
			return frameIndex < m_reconstructionFeature.taaResolveInputArgumentTables.size()
			       ? m_reconstructionFeature.taaResolveInputArgumentTables[frameIndex]
			       : rhi::ArgumentTableHandle{};
		}
	};
}
