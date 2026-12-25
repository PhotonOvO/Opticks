#include "RTSceneFeature.h"
#include "../../frame/FrameScheduler.h"
#include "../../resources/UploadManager.h"
#include "../../../rhi/RHICommandBuffer.h"
#include "../../../rhi/RHIDevice.h"
#include <algorithm>
#include <cstring>
#include <cmath>
#include <glm/gtc/type_ptr.hpp>

namespace demo
{
	const char* RTSceneFeature::applyPatches(rhi::Device& device, FrameScheduler& scheduler,
	                                        UploadManager& uploads, PatchRows& rows)
	{
		std::vector<AccelerationStructureManager::TransformPatch> refits;
		std::vector<GPUGeometryMaterialDB::Patch> shading;
		shading.reserve(rows.size());
		for (auto& [draw, row] : rows)
		{
			row.instance = asManager.instanceForDraw(draw);
			if (row.instance != geometryMaterialDB.instanceForDraw(draw)) return "Stale RT draw mapping";
			if (row.instance == UINT32_MAX) continue;
			shading.push_back(row);
			if (row.transform) refits.push_back({row.instance, *row.transform});
		}
		if (shading.empty()) return nullptr;
#ifdef HMOBILE_APPLE_TILE
		// Queue-ordered copies replace CPU writes to buffers still read by older
		// frames. Material and emitter-table edits retain the retired-reader path.
		auto& db = geometryMaterialDB;
		const bool transformsOnly = std::all_of(shading.begin(), shading.end(), [&](const auto& row) {
			return row.transform && !row.baseColor && !row.emissive &&
			       row.instance < db.m_emitterByInstance.size() &&
			       db.m_emitterByInstance[row.instance] == UINT32_MAX;
		});
		if (transformsOnly && device.getBackendInfo().type == rhi::BackendType::metal)
		{
			const size_t stride = device.getRTInstanceStride();
			if (!stride || !asManager.isValid()) return "Invalid TLAS instance layout";
			std::sort(refits.begin(), refits.end(), [](auto& a, auto& b) { return a.instance < b.instance; });
			std::vector<rhi::RTInstanceDesc> records;
			std::vector<RTInstanceShading> attributes;
			records.reserve(refits.size());
			attributes.reserve(refits.size());
			for (const auto& change : refits)
			{
				const auto id = change.instance;
				if (id >= asManager.m_instances.size() || id >= db.m_cpuInstanceShading.size() ||
				    id >= db.m_linearTransforms.size()) return "Invalid animated instance";
				auto& record = records.emplace_back(asManager.m_instances[id]);
				std::memcpy(record.transform, glm::value_ptr(change.world), sizeof(record.transform));
				auto& attr = attributes.emplace_back(db.m_cpuInstanceShading[id]);
				const auto n = glm::transpose(glm::inverse(glm::mat3(change.world)));
				for (int c=0; c<3; ++c)
					for (int r=0; r<3; ++r)
						if (!std::isfinite(n[c][r])) return "Non-invertible animated transform";
				attr.normalRow0 = {n[0][0], n[1][0], n[2][0], change.world[3][0]};
				attr.normalRow1 = {n[0][1], n[1][1], n[2][1], change.world[3][1]};
				attr.normalRow2 = {n[0][2], n[1][2], n[2][2], change.world[3][2]};
			}
			const auto bytes = stride * records.size();
			constexpr size_t attrSize = sizeof(RTInstanceShading);
			std::vector<std::byte> staging(bytes + attributes.size() * attrSize);
			if (!device.writeRTInstances(records, std::span(staging).first(bytes)))
				return "Failed to pack animated instances";
			std::memcpy(staging.data()+bytes, attributes.data(), attributes.size()*attrSize);
			refitToken = uploads.stageAndExecuteTransfer(staging, [&](rhi::CommandBuffer& cmd, const auto& src) {
				cmd.barrier(rhi::StageFlags::all, rhi::StageFlags::transfer, rhi::HazardFlags::bufferWrites);
				auto* copy = cmd.beginComputePass();
				for (size_t first=0, end; first<refits.size(); first=end)
				{
					const auto id = refits[first].instance;
					for (end=first+1; end<refits.size() && refits[end].instance == id+end-first; ++end) {}
					copy->copyBuffer(src.buffer, src.offset+first*stride, asManager.m_instanceBuffer,
					                 id*stride, (end-first)*stride);
					copy->copyBuffer(src.buffer, src.offset+bytes+first*attrSize, db.m_instanceShadingBuffer,
					                 id*attrSize, (end-first)*attrSize);
				}
				cmd.endEncoding();
				cmd.barrier(rhi::StageFlags::all, rhi::StageFlags::accelerationStructureBuild,
				            rhi::HazardFlags::bufferWrites | rhi::HazardFlags::accelerationStructure);
				asManager.encodeRefit(cmd);
			}, true);
			if (!refitToken.isValid()) throw std::runtime_error("Missing animated TLAS submission");
			for (size_t i=0; i<refits.size(); ++i)
			{
				const auto id = refits[i].instance;
				asManager.m_instances[id] = records[i];
				db.m_cpuInstanceShading[id] = attributes[i];
				db.m_linearTransforms[id] = glm::mat3(refits[i].world);
			}
			lastUpdate = {lastUpdate.revision+1, bytes, asManager.scratchBytes(), 0, 0, 1};
			return nullptr;
		}
#endif
		auto& queue = scheduler.queue();
		const auto busy = [&](rhi::SubmissionToken t) { return t.isValid() && !queue.isComplete(t); };
		if (busy(refitToken) || !scheduler.allFramesComplete())
			return "RT scene readers pending; retry after waitForRuntimeSceneReaders";
		if (!geometryMaterialDB.patchInstances(device, shading, [&] {
			if (refits.empty()) return true;
			bool encoded = false;
			refitToken = uploads.execute([&](rhi::CommandBuffer& cmd) {
				encoded = asManager.refitChanged(device, cmd, refits);
			});
			return encoded;
		})) return "RT update failed: invalid transform, unavailable buffer or TLAS packing failure";
		lastUpdate = {lastUpdate.revision + 1, refits.size() * device.getRTInstanceStride(),
		              asManager.scratchBytes(), 0, 0, refits.empty() ? 0u : 1u};
		return nullptr;
	}
}
