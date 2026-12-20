#include "SceneUploadState.h"
#include "SceneUploadPlan.h"

namespace demo
{
	bool SceneUploadState::matches(const SceneUploadResult& binding, uint64_t topology) const noexcept
	{
		return index && binding.runtimeIndex.lock() == index && active == &storage &&
		       topology != 0 && binding.runtimeTopology == topology && storage.runtimeTopology == topology;
	}

	void SceneUploadState::clearIndex() noexcept
	{
		changedDraws.clear();
		index.reset();
		materialDraws.clear();
		shadowIndices.clear();
	}

	void SceneUploadState::bind(const SceneAsset& asset, const SceneUploadPlan& plan,
	                            SceneUploadResult& result, uint64_t topology)
	{
		clearIndex();
		index = std::make_shared<RuntimeSceneIndex>();
		index->bind(asset, plan.transforms, plan.instances);
		shadowIndices.resize(result.drawRecords.size());
		for (uint32_t i = 0; i < result.shadowPackedMeshes.size(); ++i)
		{
			const auto draw = result.shadowPackedMeshes[i].drawRecordIndex;
			if (draw < shadowIndices.size()) shadowIndices[draw].push_back(i);
		}
		materialDraws.resize(result.materials.size());
		for (uint32_t i = 0; i < result.drawRecords.size(); ++i)
		{
			const auto material = result.drawRecords[i].materialIndex;
			if (material < materialDraws.size()) materialDraws[material].push_back(i);
		}
		result.runtimeIndex = index;
		storage.runtimeIndex = index;
		result.runtimeTopology = topology;
		storage.runtimeTopology = result.runtimeTopology;
	}
}
