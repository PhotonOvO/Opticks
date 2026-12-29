#include "RTSceneFeature.h"
#include "../../frame/FrameScheduler.h"
#include "../../resources/UploadManager.h"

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
			if (row.transform) refits.push_back({row.instance, *row.transform, bool(row.areas)});
		}
		if (shading.empty()) return nullptr;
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
		for(const auto& row:shading)
            if(row.baseColor || row.emissive){ ++materialRevision; break; }
        lastUpdate = {lastUpdate.revision + 1, refits.size() * device.getRTInstanceStride(),
		              asManager.scratchBytes(), 0, 0, refits.empty() ? 0u : 1u};
        for (const auto& change : refits) lastUpdate.blasRefits += change.verticesChanged;
        // A moved emitter or an edited emission factor changes the direct
        // proposal distribution even for receivers outside the swept box.
        const auto& instances=geometryMaterialDB.getCpuInstanceShading();
        for(const auto& row:shading){
            const auto& emission=instances.at(row.instance).emissive;
            if(row.emissive || (row.transform && (emission.r>0 || emission.g>0 || emission.b>0))){
                lastUpdate.emitterChanged=true;
                break;
            }
        }
		return nullptr;
	}
}
