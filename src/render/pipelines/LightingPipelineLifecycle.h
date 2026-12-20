#pragma once

namespace demo
{
	class FrameSubmission;
	class SceneTargetAccess;
	struct SurfaceFeature;
	struct LightingFeature;
	struct ReconstructionFeature;
	struct PostProcessFeature;

	struct LightingPipelineLifecycle final
	{
		FrameSubmission& m_submission;
		SceneTargetAccess& m_targets;
		SurfaceFeature& m_surfaceFeature;
		LightingFeature& m_lightingFeature;
		ReconstructionFeature& m_reconstructionFeature;
		PostProcessFeature& m_postProcessFeature;

		void build() const;
		void destroy() const;
	};
}
