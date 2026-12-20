#pragma once
#include "SceneUploadPlan.h"
#include "../renderer/RenderTypes.h"
#include "../../scene/RuntimeSceneUpdate.h"

namespace demo
{
	struct SceneUploadState final
	{
		SceneUploadState() = default;
		SceneUploadState(const SceneUploadState&) = delete;
		SceneUploadState& operator=(const SceneUploadState&) = delete;

		SceneUploadResult storage{};
		// Borrows storage or the frame's leased transaction snapshot.
		const SceneUploadResult* active{};
		std::shared_ptr<RuntimeSceneIndex> index;
		std::vector<std::vector<uint32_t>> materialDraws;
		std::vector<std::vector<uint32_t>> shadowIndices;

		void bind(const SceneAsset&, const SceneUploadPlan&, SceneUploadResult&, uint64_t topology);
		std::vector<uint32_t> changedDraws;
		[[nodiscard]] bool matches(const SceneUploadResult& binding, uint64_t topology) const noexcept;
		void clearIndex() noexcept;
	};
}
