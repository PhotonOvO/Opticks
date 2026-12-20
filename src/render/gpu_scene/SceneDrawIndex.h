#pragma once
#include "GPUSceneRegistry.h"
#include "../renderer/RenderTypes.h"
#include <unordered_map>
#include <vector>
#include <span>
#include "../resources/ShaderInterop.h"

namespace demo
{
	enum class SceneDrawBucket : uint32_t;

	struct SceneDrawIndex final
	{
		std::unordered_map<uint64_t, GPUSceneObjectHandle> objectHandleByMeshHandle;
		std::unordered_map<uint64_t, std::vector<GPUSceneObjectHandle>> objectHandlesByMeshHandle;
		std::unordered_map<uint64_t, uint32_t> drawIndexByMeshHandle;
		std::vector<GPUSceneObjectHandle> objectHandleByDrawRecord;
		std::vector<uint32_t> drawIndexByDrawRecord;
		std::vector<MeshHandle> meshHandleByDrawIndex;
		std::vector<std::vector<uint32_t>> drawIndicesByDrawRecord;
		std::vector<uint32_t> opaqueDrawIndices;
		std::vector<uint32_t> alphaTestDrawIndices;
		std::vector<uint32_t> transparentDrawIndices;

		struct PersistentDrawIdentity
		{
			uint32_t drawRecordIndex{UINT32_MAX};
			GPUSceneObjectHandle registryObjectHandle{};
			uint32_t sceneObjectIndex{UINT32_MAX};
		};

		std::vector<PersistentDrawIdentity> identities;
		void bindPersistentDrawIdentity(
		uint32_t drawIndex,
		uint32_t drawRecordIndex,
		GPUSceneObjectHandle registryObjectHandle,
		uint32_t sceneObjectIndex);
		bool applySceneObjectDenseRemap(const GPUSceneRemoveResult& removeResult, std::span<shaderio::Meshlet> meshlets);
		void append(uint64_t meshKey, MeshHandle meshHandle, uint32_t drawIndex, SceneDrawBucket bucket);
		void clear() noexcept;
	};
}
