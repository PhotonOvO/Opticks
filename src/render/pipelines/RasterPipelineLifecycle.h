#pragma once

namespace demo
{
	class FrameSubmission;
	class RasterTables;
	class CullingStreams;
	struct PipelineResources;
	struct SurfaceFeature;
	struct ShadowFeature;
	struct DebugDrawFeature;
	struct GeometryFeature;

	// Borrow module-owned pipelines only for the duration of a rebuild or shutdown.
	struct RasterPipelineLifecycle final
	{
		FrameSubmission& m_submission;
		RasterTables& m_tables;
		CullingStreams& m_visibility;
		PipelineResources& m_pipelineResources;
		SurfaceFeature& m_surfaceFeature;
		ShadowFeature& m_shadowFeature;
		DebugDrawFeature& m_debugDrawFeature;
		GeometryFeature& m_geometryFeature;

		void rebuild() const;
		void destroy() const;
	};
}
