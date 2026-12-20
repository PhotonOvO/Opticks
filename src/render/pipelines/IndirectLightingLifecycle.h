#pragma once
#include "../resources/PersistentRenderTargets.h"

namespace demo
{
	class FrameSubmission;
	class SceneTargetAccess;
	struct ScreenSpaceFeature;
	struct ReconstructionFeature;
	struct HybridRTFeature;
	struct FramePolicy;
	struct RadianceCacheFeature;
	struct ShadowFeature;
	struct FurnaceResources;

	struct IndirectLightingLifecycle final
	{
		FrameSubmission& m_submission;
		SceneTargetAccess& m_sceneTargets;
		ScreenSpaceFeature& m_screenSpaceFeature;
		ReconstructionFeature& m_reconstructionFeature;
		HybridRTFeature* m_hybridRTFeature;
		FramePolicy& m_policy;
		RadianceCacheFeature& m_radianceCacheFeature;
		ShadowFeature& m_shadowFeature;
		PersistentRenderTargets& m_targets;
		FurnaceResources& m_furnace;
		bool m_useHybridGraph;

		void initialize() const;
		void shutdown() const;
		[[nodiscard]] bool resize(float scale, bool furnace, const PersistentRenderTargets::Upload& upload) const;
		void buildPipelines() const;
		void releasePipelines() const;
	};
}
