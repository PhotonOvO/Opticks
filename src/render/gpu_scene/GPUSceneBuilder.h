#pragma once
#include "../renderer/RenderTypes.h"
namespace demo
{
	struct GeometryFeature;
	struct SceneDrawIndex;
	class GPUSceneRegistry;
	struct RendererRuntimeStats;
	struct GltfModel;
	struct SceneAsset;
	struct SceneUploadPlan;

	struct GPUSceneBuilder final
	{
		GeometryFeature& m_geometryFeature;
		SceneDrawIndex& m_drawIndex;
		GPUSceneRegistry& m_sceneRegistry;
		RendererRuntimeStats& m_runtimeStats;

		[[nodiscard]] bool build(const GltfModel&, const GltfUploadResult&);
		[[nodiscard]] bool build(const SceneAsset&, const SceneUploadPlan&, const SceneUploadResult&);
	};
}
