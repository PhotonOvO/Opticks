#pragma once

#include "SceneDrawIndex.h"
#include "SceneUploadState.h"
#include "../draw/VisibilityResources.h"
#include <stdexcept>

namespace demo
{
	// CPU borrows expire on scene mutation. Device retirement is tracked independently.
	struct SceneFrameView
	{
		const GPUSceneRegistry& registry;
		const SceneDrawIndex& draws;
		const SceneUploadResult* upload;
		uint64_t topology;
		uint64_t shadowVersion;
	};

	class GPUScene final
	{
		bool recorded{};
	public:
		GPUSceneRegistry registry;
		SceneUploadState upload;
		SceneDrawIndex draws;
		VisibilityResources visibility;
		uint64_t topology{1};
		std::vector<shaderio::DrawUniforms> persistentDrawData;
		std::vector<SceneUploadResult::SceneDrawRecord> sceneDrawRecords;
		std::vector<uint32_t> dirtyPersistentDrawIndices;
		bool persistentDrawDataDirty{false};
		bool previousTransformResetPending{false};
		bool pending{};

		SceneFrameView snapshot(uint64_t shadowVersion) const noexcept
		{
			return {registry, draws, upload.active, topology, shadowVersion};
		}

		void recordUpload(rhi::CommandBuffer& cmd, uint32_t slot)
		{
			if (recorded) throw std::logic_error("Duplicate upload in graphics slot");
			registry.recordUpdates(cmd, slot);
			recorded = true;
		}

		template<class Submit, class Stats>
		void submitUpload(Submit submit, Stats& stats)
		{
			try { submit(); }
			catch (...)
			{
				pending |= recorded || registry.isDirty();
				recorded = false;
				throw;
			}
			if (!recorded) return;
			registry.commitUpdates();
			recorded = false;
			stats.lastSceneUpload = registry.lastUpload();
		}

		void copyMetadata(SceneUploadResult& ioResult) const
		{
			if (upload.active != &upload.storage
				|| ioResult.meshes.size() != upload.storage.meshes.size())
			{
				return;
			}

			for (size_t meshIndex = 0; meshIndex < ioResult.meshes.size(); ++meshIndex)
			{
				if (ioResult.meshes[meshIndex] != upload.storage.meshes[meshIndex])
				{
					return;
				}
			}

			// CPU metadata only. The GPU-driven scene view already points at the active
			// storage; FrameSubmission copies this snapshot into the current shadow frame-slot
			// buffers only after that slot's fence has been waited.
			ioResult.drawRecords = upload.storage.drawRecords;
			ioResult.instanceToDrawRecord = upload.storage.instanceToDrawRecord;
			ioResult.drawCommandToDrawRecord = upload.storage.drawCommandToDrawRecord;
			ioResult.opaqueDrawIndices = upload.storage.opaqueDrawIndices;
			ioResult.alphaTestDrawIndices = upload.storage.alphaTestDrawIndices;
			ioResult.transparentDrawIndices = upload.storage.transparentDrawIndices;
			ioResult.shadowCasterDrawIndices = upload.storage.shadowCasterDrawIndices;
			ioResult.transparentDrawDistances = upload.storage.transparentDrawDistances;
			ioResult.shadowPackedMeshes = upload.storage.shadowPackedMeshes;
		}
	};
}
