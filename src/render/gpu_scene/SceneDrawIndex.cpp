#include "SceneDrawIndex.h"
#include "SceneUploadPlan.h"

namespace demo
{
	void SceneDrawIndex::append(uint64_t meshKey, MeshHandle meshHandle, uint32_t drawIndex,
	                                              SceneDrawBucket bucket)
	{
		drawIndexByMeshHandle[meshKey] = drawIndex;
		if (drawIndex >= meshHandleByDrawIndex.size())
		{
			meshHandleByDrawIndex.resize(drawIndex + 1u, kNullMeshHandle);
		}
		meshHandleByDrawIndex[drawIndex] = meshHandle;

		switch (bucket)
		{
		case SceneDrawBucket::Transparent:
			transparentDrawIndices.push_back(drawIndex);
			break;
		case SceneDrawBucket::AlphaMask:
			alphaTestDrawIndices.push_back(drawIndex);
			break;
		case SceneDrawBucket::Opaque:
		default:
			opaqueDrawIndices.push_back(drawIndex);
			break;
		}
	}

	void SceneDrawIndex::bindPersistentDrawIdentity(
		uint32_t drawIndex,
		uint32_t drawRecordIndex,
		GPUSceneObjectHandle registryObjectHandle,
		uint32_t sceneObjectIndex)
	{
		if (drawIndex >= identities.size())
		{
			identities.resize(drawIndex + 1u);
		}
		identities[drawIndex] = PersistentDrawIdentity{
			.drawRecordIndex = drawRecordIndex,
			.registryObjectHandle = registryObjectHandle,
			.sceneObjectIndex = sceneObjectIndex,
		};

		if (drawRecordIndex == UINT32_MAX)
		{
			return;
		}
		if (drawRecordIndex >= drawIndicesByDrawRecord.size())
		{
			drawIndicesByDrawRecord.resize(drawRecordIndex + 1u);
		}
		drawIndicesByDrawRecord[drawRecordIndex].push_back(drawIndex);
		if (drawRecordIndex >= drawIndexByDrawRecord.size())
		{
			drawIndexByDrawRecord.resize(drawRecordIndex + 1u, UINT32_MAX);
		}
		if (drawIndexByDrawRecord[drawRecordIndex] == UINT32_MAX)
		{
			drawIndexByDrawRecord[drawRecordIndex] = drawIndex;
		}
	}

	bool SceneDrawIndex::applySceneObjectDenseRemap(const GPUSceneRemoveResult& removeResult, std::span<shaderio::Meshlet> meshlets)
	{
		if (!removeResult.hasDenseRemap())
		{
			return true;
		}

		bool remappedAnyDraw = false;
		for (uint32_t drawIndex = 0;
		     drawIndex < static_cast<uint32_t>(identities.size());
		     ++drawIndex)
		{
			PersistentDrawIdentity& identity = identities[drawIndex];
			if (identity.registryObjectHandle != removeResult.movedObject)
			{
				continue;
			}
			if (drawIndex >= meshlets.size()
				|| (identity.sceneObjectIndex != removeResult.movedFromDenseIndex
					&& identity.sceneObjectIndex != removeResult.movedToDenseIndex)
				|| (meshlets[drawIndex].objectIndex != removeResult.movedFromDenseIndex
					&& meshlets[drawIndex].objectIndex != removeResult.movedToDenseIndex))
			{
				return false;
			}

			remappedAnyDraw = true;
		}
		// Publish only after every draw in the relocation has been validated.
		for (size_t i = 0; i < identities.size(); ++i)
		{
			auto& entry = identities[i];
			if (entry.registryObjectHandle != removeResult.movedObject) continue;
			entry.sceneObjectIndex = removeResult.movedToDenseIndex;
			meshlets[i].objectIndex = removeResult.movedToDenseIndex;
		}
		return remappedAnyDraw;
	}

	void SceneDrawIndex::clear() noexcept
	{
		identities.clear();
		objectHandleByMeshHandle.clear();
		objectHandlesByMeshHandle.clear();
		drawIndexByMeshHandle.clear();
		objectHandleByDrawRecord.clear();
		drawIndexByDrawRecord.clear();
		meshHandleByDrawIndex.clear();
		drawIndicesByDrawRecord.clear();
		opaqueDrawIndices.clear();
		alphaTestDrawIndices.clear();
		transparentDrawIndices.clear();
	}
}
