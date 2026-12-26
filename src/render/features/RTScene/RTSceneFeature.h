#pragma once

#include "../../gpu_scene/AccelerationStructureManager.h"
#include "../../gpu_scene/GPUGeometryMaterialDB.h"
#include "../../renderer/RenderTypes.h"
#include <functional>
#include <stdexcept>
#include <span>
#include <unordered_map>

namespace demo
{
	class FrameScheduler;
	class UploadManager;

	struct RTSceneFeature
	{
		uint64_t topology{};
		struct UpdateStats
		{
			uint64_t revision{};
			uint64_t instanceUploadBytes{};
			uint64_t peakScratchBytes{};
			uint32_t blasBuilds{};
			uint32_t tlasBuilds{};
			uint32_t tlasUpdates{};
            uint32_t blasRefits{};
            bool hasDirtyBounds{};
            glm::vec3 dirtyMin{},dirtyMax{};
		} lastUpdate;
        uint64_t materialRevision{};
		rhi::SubmissionToken refitToken{};
		using PatchRows = std::unordered_map<uint32_t, GPUGeometryMaterialDB::Patch>;
		[[nodiscard]] const char* applyPatches(rhi::Device&, FrameScheduler&, UploadManager&, PatchRows&);

		AccelerationStructureManager asManager;
		GPUGeometryMaterialDB geometryMaterialDB;
		uint32_t rtgiInstanceCount{0u};

		using Draw = SceneUploadResult::SceneDrawRecord;
		using Upload = std::function<rhi::SubmissionToken(std::function<void(rhi::CommandBuffer&)>)>;
		using MeshLookup = std::function<const MeshRecord*(MeshHandle)>;
		using MaterialLookup = std::function<GPUGeometryMaterialDB::MaterialResolve(const Draw&, const MeshRecord&)>;

		bool rebuild(rhi::Device& device, const Upload& upload, std::span<const Draw> draws,
		             const MeshLookup& mesh, const MaterialLookup& material,
		             rhi::BufferHandle vertices, rhi::BufferHandle indices,
		             std::span<const rhi::TextureViewHandle> textures)
		{
			auto* queue = device.getQueue(rhi::QueueClass::graphics);
			if (!queue || !upload) return false;
			const auto complete = [&](std::function<void(rhi::CommandBuffer&)> record) {
				const auto token = upload(std::move(record));
				if (!token.isValid()) throw std::runtime_error("RT scene upload returned no token");
				queue->wait(token);
			};
			rtgiInstanceCount = 0;
			if (!asManager.rebuildScene(device, complete, draws, mesh, vertices, indices) ||
			    !geometryMaterialDB.rebuild(device, complete, draws, mesh, material, vertices, indices, textures) ||
			    asManager.getInstanceCount() != geometryMaterialDB.getInstanceCount())
				return false;
			for (uint32_t draw = 0; draw < draws.size(); ++draw)
				if (asManager.instanceForDraw(draw) != geometryMaterialDB.instanceForDraw(draw)) return false;
			rtgiInstanceCount = geometryMaterialDB.getInstanceCount();
			refitToken = {};
			++materialRevision;
            lastUpdate = {lastUpdate.revision + 1, uint64_t(rtgiInstanceCount) * device.getRTInstanceStride(),
			              asManager.scratchBytes(), asManager.getBlasCount(), 1, 0};
			return true;
		}

		void shutdown(rhi::Device& device)
		{
			refitToken = {};
			lastUpdate = {};
            materialRevision=0;
			topology = 0;
			asManager.shutdown(device);
			geometryMaterialDB.shutdown(device);
			rtgiInstanceCount = 0;
		}
	};
}
