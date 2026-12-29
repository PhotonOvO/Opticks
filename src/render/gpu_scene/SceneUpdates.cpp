#include "../frame/FrameTuning.h"
#include "../diagnostics/OwnershipDiagnostics.h"
#include "../renderer/IRenderer.h"
#include "../frame/FrameOperations.h"
#include "../pipelines/RendererPipelines.h"
#include "SceneUploadMath.h"
#include "../../loader/GltfLoader.h"
#include "../../core/ProfilerMarkers.h"
#include "../resources/ArgumentTables.h"
#include "../resources/BatchUploadContext.h"
#include "../view/ClipSpaceConvention.h"
#include "../resources/EmbeddedShaderLibrary.h"
#include "MeshSDFQuality.h"
#include "../resources/UploadUtils.h"
#include "../../loader/Ktx2Loader.h"
#include "../../loader/SDFLoader.h"
#include "SceneUploadPlan.h"


#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <filesystem>
#include <limits>
#include <mutex>
#include <optional>
#include <random>
#include <span>
#include <unordered_map>
#include <utility>

namespace demo
{
	using namespace frame_detail;
	namespace
	{
		void includeBoundsSphere(glm::vec3& boundsMin, glm::vec3& boundsMax, bool& boundsValid, const glm::vec4& sphere)
		{
			if (sphere.w <= 0.0f)
			{
				return;
			}

			const glm::vec3 center = glm::vec3(sphere);
			const glm::vec3 extent(sphere.w);
			const glm::vec3 sphereMin = center - extent;
			const glm::vec3 sphereMax = center + extent;
			boundsMin = boundsValid ? glm::min(boundsMin, sphereMin) : sphereMin;
			boundsMax = boundsValid ? glm::max(boundsMax, sphereMax) : sphereMax;
			boundsValid = true;
		}

		void includeMeshBounds(glm::vec3& boundsMin, glm::vec3& boundsMax, bool& boundsValid, const MeshRecord& mesh)
		{
			boundsMin = boundsValid ? glm::min(boundsMin, mesh.worldBoundsMin) : mesh.worldBoundsMin;
			boundsMax = boundsValid ? glm::max(boundsMax, mesh.worldBoundsMax) : mesh.worldBoundsMax;
			boundsValid = true;
		}

	}

	void SceneUpdates::installResourceBindings() noexcept
	{
		m_sceneResources.selectBloom(m_postProcessFeature.bloomEnabled);
		m_assets.setResourceBinding(RendererResourceBinding{
			.scene = &m_sceneResourceBinding,
			.mesh = &m_sceneMeshResourceBinding,
			.light = &m_sceneLightResourceBinding,
		});
	}
	void SceneUpdates::waitForIdle()
	{
		m_submission.waitForIdle();
		uploadPendingMeshletsAfterIdle();
	}

	SceneUploadResult SceneUpdates::commitSceneUploadPlan(IndirectLighting&, const SceneAsset& asset,
	                                                           const SceneUploadPlan& plan,
	                                                           rhi::CommandBuffer& cmd)
	{
		VKDEMO_CPU_SCOPE("Renderer.CommitSceneUploadPlan");
		beginSceneReplacement();
		SceneUploadResult result = m_assets.commitSceneUploadPlan(asset, plan, cmd);
		m_scene.upload.storage = result;
		rebuildRenderScene(asset, plan, m_scene.upload.storage, cmd);
		m_scene.upload.bind(asset, plan, result, m_scene.topology);
		return result;
	}

	void SceneUpdates::uploadGltfModelBatch(const GltfModel& model,
	                                             std::span<const uint32_t> textureIndices,
	                                             std::span<const uint32_t> materialIndices,
	                                             std::span<const uint32_t> meshIndices,
	                                             GltfUploadResult& ioResult,
	                                             rhi::CommandBuffer& cmd)
	{
		m_assets.uploadGltfModelBatch(model, textureIndices, materialIndices, meshIndices, ioResult, cmd);
		m_scene.upload.storage = ioResult;
		rebuildRenderScene(model, m_scene.upload.storage, cmd);
	}

	void SceneUpdates::beginSceneReplacement()
	{
		// The meshlet and registry buffers are shared by every in-flight frame slot.
		// A replace upload must retire all readers before clearRenderScene destroys
		// or reuses those allocations. Explicit uploadGltfModelBatch remains append-only.
		m_submission.waitForIdle();
		// A lazy RT build must never reuse the previous scene's instance ordering.
		if (m_rays) m_rays->scene.shutdown(m_submission.getRHIDevice());
		clearRenderScene();
		m_surfaceFeature.hiZDepthPyramid.resize(m_sceneTargets.getSceneExtent());
	}

	void SceneUpdates::destroyGltfResources(const GltfUploadResult& result)
	{
		clearRenderScene();
		m_scene.upload.storage = {};
		m_scene.upload.active = nullptr;
		m_assets.destroyGltfResources(result);
	}

	void SceneUpdates::clearShadowPackedBufferMirrors()
	{
		m_shadowFeature.shadowPackedVertexBufferRHI = {};
		m_shadowFeature.shadowPackedIndexBufferRHI = {};
	}

	void SceneUpdates::waitForRuntimeSceneReaders()
	{
		if ((!m_rays || !m_rays->scene.asManager.isValid())) return;
		auto& scheduler = m_submission.m_runtime.frameScheduler;
		if (scheduler.isRecording()) throw std::logic_error("Cannot retire RT readers during frame recording");
		auto& queue = scheduler.queue();
		for (uint32_t slot = 0; slot < scheduler.frameCount(); ++slot) scheduler.waitForFrame(slot);
		if (m_rays->scene.refitToken.isValid() && !queue.isComplete(m_rays->scene.refitToken))
			queue.wait(m_rays->scene.refitToken);
	}

	const char* SceneUpdates::applyRuntimeUpdate(IndirectLighting& gi, SceneAsset& asset, const SceneUploadResult& binding,
	                                                RuntimeSceneUpdate changes)
	{
		const auto& live = m_scene.upload.storage;
		if (!m_scene.upload.matches(binding, m_scene.topology))
			return "Stale runtime scene binding";
		if (m_submission.m_runtime.frameScheduler.isRecording()) return "Runtime updates require a frame boundary";
		const auto patch = m_scene.upload.index->prepare(asset, changes);
		if (patch.poses.empty() && patch.materials.empty() && changes.deformations.empty()) return nullptr;

		if (!changes.pageGeometry && gi.needsRayTracingScene()) gi.ensureRayTracingScene();
		const bool hybrid = !changes.pageGeometry && m_data.m_useHybridGraph && m_rays && m_rays->scene.topology == m_scene.topology &&
		                    m_rays->scene.asManager.isValid();
		if (!changes.pageGeometry && gi.needsRayTracingScene() && !hybrid)
			return "Requested RT scene is not ready";
		if (hybrid && m_rays->scene.asManager.getInstanceCount() != m_rays->scene.geometryMaterialDB.getInstanceCount())
			return "RT geometry and shading tables disagree";
        struct VertexPatch {
            uint32_t draw;
            std::vector<float> vertices;
            bool settle;
        };
        std::vector<VertexPatch> vertexPatches;
        bool geometryChanged=false, promote=false;
        for(const auto& pose:changes.deformations){
            if(!hybrid || pose.node>=asset.nodes.size() || pose.positions.empty() ||
               pose.positions.size()!=pose.normals.size() ||
               (!pose.previous.empty() && pose.previous.size()!=pose.positions.size()))
                return "Invalid evaluated mesh pose";
            const auto instances=m_scene.upload.index->instances(pose.node);
            if(instances.empty())return "Evaluated mesh has no instances";
            for(auto instance:instances){
                const auto draw=live.instanceToDrawRecord.at(instance);
                if(draw>=live.drawRecords.size())return "Evaluated mesh has no draw";
                const auto& rec=live.drawRecords[draw];
                const auto* mesh=getMeshPool().tryGet(rec.meshHandle);
                const auto& src=asset.meshes.at(rec.meshIndex);
                if(!mesh || mesh->vertexStride!=48 || mesh->vertexCount!=src.vertexCount ||
                   pose.positions.size()!=size_t(src.vertexCount)*3 || mesh->normalTextureIndex>=0 ||
                   src.vertexOffset+size_t(src.vertexCount)*48>asset.totalVertexBytes() ||
                   src.indexOffset+size_t(src.indexCount)*4>asset.totalIndexBytes())
                    return "Incompatible Blender corner layout";
                auto& rt=m_rays->scene;
                auto index=rt.geometryMaterialDB.instanceForDraw(draw);
                if(index>=rt.geometryMaterialDB.getCpuInstanceShading().size() ||
                   index!=rt.asManager.instanceForDraw(draw))return "Missing evaluated RT mesh";
                promote |= !pose.settle && !mesh->deformable;
                vertexPatches.push_back({draw,{},pose.settle});
                auto& data=vertexPatches.back().vertices;
                data.resize(size_t(src.vertexCount)*12);
                std::memcpy(data.data(),asset.vertexDataPtr()+src.vertexOffset,data.size()*sizeof(float));
                for(size_t i=0;i<src.vertexCount;++i){
                    auto* v=data.data()+12*i;
                    // Blender supplies split corners without tangent-space normal
                    // maps. Reserve tangent.w=-4 for previous local positions.
                    if(!pose.settle){
                        std::copy_n(pose.previous.empty()?v:pose.previous.data()+3*i,3,v+8);
                        v[11]=-4.f;
                    }
                    std::copy_n(pose.positions.data()+3*i,3,v);
                    std::copy_n(pose.normals.data()+3*i,3,v+3);
                    for(unsigned k=0;k<12;k++)if(!std::isfinite(v[k]))return "Nonfinite evaluated vertex";
                }
                geometryChanged|=!pose.settle;
            }
        }
		RTSceneFeature::PatchRows rows;
		std::vector<std::pair<uint32_t, const glm::mat4*>> transforms;
		for (const auto& [node, pose] : patch.poses)
		{
			for (const auto instance : m_scene.upload.index->instances(node))
			{
				if (instance >= live.instanceToDrawRecord.size()) return "Invalid runtime instance";
				const auto draw = live.instanceToDrawRecord[instance];
				if (draw == UINT32_MAX) continue;
				if (draw >= live.drawRecords.size() || live.drawRecords[draw].instanceIndex != instance)
					return "Invalid runtime draw mapping";
				const auto& record = live.drawRecords[draw];
				if (record.worldTransform == pose.world) continue;
				uint32_t dense{};
				if (draw >= m_scene.draws.objectHandleByDrawRecord.size() ||
				    !m_scene.registry.tryGetDenseIndex(m_scene.draws.objectHandleByDrawRecord[draw], dense) ||
				    !m_geometryFeature.sceneMeshPool.tryGet(record.meshHandle))
					return "Runtime transform has no live GPU scene object";
				transforms.emplace_back(instance, &pose.world);
				if (hybrid) rows[draw].transform = &pose.world;
			}
		}
		for (const auto& [slot, material] : patch.materials)
		{
			if (slot >= live.materials.size() || slot >= m_scene.upload.materialDraws.size() ||
			    !m_assets.setRuntimeMaterialFactors(live.materials[slot], material.baseColor,
			                                          material.metallic, material.roughness,
			                                          material.emissive ? &*material.emissive : nullptr, true))
				return "Runtime material is unavailable or opacity changed";
			if (hybrid)
				for (const auto draw : m_scene.upload.materialDraws[slot])
				{
					auto& row = rows[draw];
					row.baseColor = &material.baseColor;
					row.metallic = material.metallic;
					row.roughness = material.roughness;
					row.emissive = material.emissive ? &*material.emissive : nullptr;
				}
		}

        // Capture both ends of a runtime edit. Multiple unobserved revisions
        // or a whole-scene replacement still force a full invalidation.
        glm::vec3 dirtyMin{},dirtyMax{};
        bool dirty=false;
        auto collectBounds=[&]{
            for(const auto& [draw,row]:rows)
                includeBoundsSphere(dirtyMin,dirtyMax,dirty,live.drawRecords[draw].boundsSphere);
            for(const auto& pose:vertexPatches)
                if(!pose.settle)includeBoundsSphere(dirtyMin,dirtyMax,dirty,live.drawRecords[pose.draw].boundsSphere);
        };
        if(hybrid)collectBounds();
        if(!vertexPatches.empty())waitForRuntimeSceneReaders();
        if (!rows.empty() && !geometryChanged)
		{
			auto& runtime = m_submission.m_runtime;
			if (const auto* error = m_rays->scene.applyPatches(
				m_submission.getRHIDevice(), runtime.frameScheduler, runtime.uploadManager, rows))
				return error;
		}

		for (const auto& [instance, world] : transforms)
			updateInstanceTransform(instance, *world);
		if (!transforms.empty()) refreshSceneView();
		for (const auto& [slot, material] : patch.materials)
		{
			if (!m_assets.setRuntimeMaterialFactors(live.materials[slot], material.baseColor,
			                                         material.metallic, material.roughness,
			                                          material.emissive ? &*material.emissive : nullptr, false))
				throw std::logic_error("Runtime material invalidated during publication");
			for (const auto draw : m_scene.upload.materialDraws[slot]) markRuntimeDrawDirty(draw);
		}
        if(!vertexPatches.empty()){
            auto& uploader=m_submission.m_runtime.uploadManager;
            for(const auto& item:vertexPatches){
                const auto& rec=live.drawRecords[item.draw];
                const auto& src=asset.meshes[rec.meshIndex];
                const auto& mesh=*getMeshPool().tryGet(rec.meshHandle);
                auto bytes=std::as_bytes(std::span(item.vertices));
                auto token=uploader.stageAndExecuteTransfer(bytes,[&](rhi::CommandBuffer& cmd,const auto& slice){
                    auto* copy=cmd.beginComputePass();
                    copy->copyBuffer(slice.buffer,slice.offset,mesh.vertexBuffer,mesh.vertexBufferOffset,slice.size);
                    if(!promote){
                        auto& db=m_rays->scene.geometryMaterialDB;
                        auto offset=db.getCpuInstanceShading()[db.instanceForDraw(item.draw)].geometry.x;
                        copy->copyBuffer(slice.buffer,slice.offset,db.getVertexArena(),offset,slice.size);
                    }
                    cmd.endEncoding();
                });
                if(!token.isValid())throw std::runtime_error("Failed to upload mesh pose");
                if(item.settle)continue;
                getMeshPool().updateDeformedBounds(rec.meshHandle,
                    {reinterpret_cast<const uint8_t*>(bytes.data()),bytes.size()},
                    {reinterpret_cast<const uint32_t*>(asset.indexDataPtr()+src.indexOffset),src.indexCount});
                updateInstanceTransform(rec.instanceIndex,rec.worldTransform);
                auto& row=rows[item.draw];
                row.transform=&rec.worldTransform;
                row.areas=mesh.triangleAreaVectors;
            }
            uploader.flush(true);
            if(geometryChanged)refreshSceneView();
            if(geometryChanged && !promote){
                auto& runtime=m_submission.m_runtime;
                if(auto error=m_rays->scene.applyPatches(m_submission.getRHIDevice(),
                    runtime.frameScheduler,uploader,rows))throw std::runtime_error(error);
            }
            if(promote){
                auto& rt=m_rays->scene;
                const auto revision=rt.materialRevision;
                // Existing BLAS are compacted static builds. Rebuild the ray
                // scene after updating geometry, retaining the raster binding.
                if(!gi.rebuildRayTracingScene(live,"evaluated mesh"))
                    throw std::runtime_error("Failed to rebuild evaluated mesh acceleration structures");
                if(patch.materials.empty())rt.materialRevision=revision;
            }
        }
		if(hybrid && dirty){
            collectBounds();
            auto& revision=m_rays->scene.lastUpdate;
            revision.hasDirtyBounds=true;
            revision.dirtyMin=dirtyMin;
            revision.dirtyMax=dirtyMax;
        }
        m_scene.upload.index->publish(asset, patch);
		if (!patch.materials.empty() || !transforms.empty())
		{
			m_reconstructionFeature.history.frame.reference.restartedThisFrame = true;
			if (hybrid) m_reconstructionFeature.history.resetDenoise();
			if (!patch.materials.empty()) m_reconstructionFeature.history.resetTAA();
		}
		return nullptr;
	}

	void SceneUpdates::markRuntimeDrawDirty(uint32_t draw)
	{
		if (draw < m_scene.draws.drawIndicesByDrawRecord.size() && !m_scene.draws.drawIndicesByDrawRecord[draw].empty())
		{
			for (const auto index : m_scene.draws.drawIndicesByDrawRecord[draw]) markPersistentDrawDirty(index);
		}
		else if (draw < m_scene.draws.drawIndexByDrawRecord.size() && m_scene.draws.drawIndexByDrawRecord[draw] != UINT32_MAX)
			markPersistentDrawDirty(m_scene.draws.drawIndexByDrawRecord[draw]);
	}

	void SceneUpdates::updateInstanceTransform(uint32_t instanceIndex, const glm::mat4& transform)
	{
		if (m_scene.upload.active != &m_scene.upload.storage
			|| instanceIndex >= m_scene.upload.storage.instanceToDrawRecord.size())
		{
			return;
		}

		const uint32_t drawRecordIndex = m_scene.upload.storage.instanceToDrawRecord[instanceIndex];
		if (drawRecordIndex == UINT32_MAX || drawRecordIndex >= m_scene.upload.storage.drawRecords.size())
		{
			return;
		}

		SceneUploadResult::SceneDrawRecord& drawRecord =
			m_scene.upload.storage.drawRecords[drawRecordIndex];
		const MeshHandle meshHandle = drawRecord.meshHandle;
		if (meshHandle.isNull())
		{
			return;
		}

		const MeshRecord* meshRecord = m_geometryFeature.sceneMeshPool.tryGet(meshHandle);
		if (meshRecord == nullptr)
		{
			return;
		}
		advanceShadowContentVersion();

		if (drawRecordIndex >= m_reconstructionFeature.history.transforms.size())
		{
			m_reconstructionFeature.history.transforms.resize(drawRecordIndex + 1u);
			m_reconstructionFeature.history.transforms[drawRecordIndex] =
				makeSubmittedTransformHistory(drawRecord.worldTransform);
		}
		SubmittedTransformHistory& transformHistory = m_reconstructionFeature.history.transforms[drawRecordIndex];
		updateSubmittedTransformHistory(transformHistory, transform);

		const glm::vec4 boundsSphere = computeTransformedBoundsSphere(*meshRecord, transform);
		drawRecord.worldTransform = transformHistory.currentWorldTransform;
		drawRecord.boundsSphere = boundsSphere;
		if (drawRecordIndex < m_scene.sceneDrawRecords.size())
		{
			m_scene.sceneDrawRecords[drawRecordIndex].worldTransform = transformHistory.currentWorldTransform;
			m_scene.sceneDrawRecords[drawRecordIndex].boundsSphere = boundsSphere;
		}
		const auto updateShadow = [&](ShadowPackedMesh& packed) {
			updateShadowPackedMeshRuntimeState(packed, transformHistory.currentWorldTransform,
			                                  transformHistory.previousWorldTransform, boundsSphere);
		};
		if (m_scene.upload.index && m_scene.upload.storage.runtimeTopology == m_scene.topology &&
		    drawRecordIndex < m_scene.upload.shadowIndices.size())
		{
			for (auto i : m_scene.upload.shadowIndices[drawRecordIndex])
				updateShadow(m_scene.upload.storage.shadowPackedMeshes[i]);
			m_scene.upload.changedDraws.push_back(drawRecordIndex);
		}
		else
		{
			for (auto& packed : m_scene.upload.storage.shadowPackedMeshes)
				if (packed.drawRecordIndex == drawRecordIndex) updateShadow(packed);
		}

		const GPUSceneObjectHandle objectHandle =
			drawRecordIndex < m_scene.draws.objectHandleByDrawRecord.size()
				? m_scene.draws.objectHandleByDrawRecord[drawRecordIndex]
				: kNullGPUSceneObjectHandle;
		const bool registryUpdated = !objectHandle.isNull()
			&& m_scene.registry.updateTransform(
				objectHandle, transformHistory.currentWorldTransform, boundsSphere);

		markRuntimeDrawDirty(drawRecordIndex);
		m_scene.pending = m_scene.pending || registryUpdated;
		m_data.m_runtimeStats.pendingSceneUpdates = m_scene.pending ? 1u : 0u;
	}

	bool SceneUpdates::tryGetMeshHandleForDrawIndex(uint32_t drawIndex, MeshHandle& outHandle) const
	{
		if (drawIndex >= m_scene.draws.meshHandleByDrawIndex.size())
		{
			return false;
		}
		outHandle = m_scene.draws.meshHandleByDrawIndex[drawIndex];
		return !outHandle.isNull();
	}

	std::span<const uint32_t> SceneUpdates::getOpaqueDrawIndices() const
	{
		return m_scene.draws.opaqueDrawIndices;
	}

	std::span<const uint32_t> SceneUpdates::getAlphaTestDrawIndices() const
	{
		return m_scene.draws.alphaTestDrawIndices;
	}

	std::span<const uint32_t> SceneUpdates::getTransparentDrawIndices() const
	{
		return m_scene.draws.transparentDrawIndices;
	}


	void SceneUpdates::recordSceneUpload(rhi::CommandBuffer& cmd)
	{
		const auto slot = m_submission.m_runtime.uploadManager.graphicsRecordingSlot(cmd);
		if (!slot)
			throw std::logic_error("Scene uploads require a graphics executeUploadCommand slot");
		m_scene.recordUpload(cmd, *slot);
	}

	void SceneUpdates::flushPendingSceneUploads()
	{
		VKDEMO_CPU_SCOPE("Renderer.FlushSceneUploads");
		if (!m_scene.pending)
		{
			return;
		}
		if (!m_scene.registry.isDirty())
		{
			m_scene.pending = false;
			m_data.m_runtimeStats.pendingSceneUpdates = 0;
			return;
		}

		executeUploadCommand([this](rhi::CommandBuffer& cmdBuffer)
		{
			recordSceneUpload(cmdBuffer);
		});
		m_scene.pending = false;
		m_scene.persistentDrawDataDirty = true;
		if (m_scene.upload.changedDraws.empty() || m_scene.upload.storage.runtimeTopology != m_scene.topology)
			m_scene.dirtyPersistentDrawIndices.clear();
		m_data.m_runtimeStats.sceneUploadCount += 1;
		m_data.m_runtimeStats.pendingSceneUpdates = 0;
		m_data.m_runtimeStats.objectCount = m_scene.registry.getObjectCount();
	}

	void SceneUpdates::advanceSceneTopologyVersion()
	{
		++m_scene.topology;
		advanceShadowContentVersion();
		m_peerVisibility.invalidateSortedBootstrapStates();
		m_peerVisibility.invalidateRawCullingBootstrapStates();
	}

	void SceneUpdates::advanceShadowContentVersion()
	{
		++m_shadowFeature.shadowContentVersion;
		if (m_shadowFeature.shadowContentVersion == 0u)
		{
			++m_shadowFeature.shadowContentVersion;
		}
	}

	void SceneUpdates::markPersistentDrawDirty(uint32_t drawIndex)
	{
		m_scene.persistentDrawDataDirty = true;
		m_scene.dirtyPersistentDrawIndices.push_back(drawIndex);
	}

	std::vector<FrameTypes::DirtyRange> SceneUpdates::buildPersistentDrawDirtyRanges() const
	{
		if (m_scene.dirtyPersistentDrawIndices.empty())
		{
			return {};
		}

		std::vector<uint32_t> sortedIndices = m_scene.dirtyPersistentDrawIndices;
		std::sort(sortedIndices.begin(), sortedIndices.end());
		sortedIndices.erase(std::unique(sortedIndices.begin(), sortedIndices.end()), sortedIndices.end());

		std::vector<DirtyRange> ranges;
		ranges.reserve(sortedIndices.size());

		DirtyRange currentRange{sortedIndices.front(), 1u};
		for (size_t i = 1; i < sortedIndices.size(); ++i)
		{
			const uint32_t drawIndex = sortedIndices[i];
			if (drawIndex == currentRange.first + currentRange.count)
			{
				currentRange.count += 1u;
				continue;
			}

			ranges.push_back(currentRange);
			currentRange = DirtyRange{drawIndex, 1u};
		}

		ranges.push_back(currentRange);
		return ranges;
	}

	void SceneUpdates::preparePersistentDrawData()
	{
		VKDEMO_CPU_SCOPE("Renderer.PreparePersistentDrawData");
		if (!m_peerVisibility.m_visibilityInputs.usePersistentCullingObjects)
		{
			return;
		}

		if (!m_scene.persistentDrawDataDirty && !m_scene.previousTransformResetPending && !m_scene.persistentDrawData.empty())
		{
			return;
		}

		const bool resetPreviousTransforms = m_scene.previousTransformResetPending && !m_scene.persistentDrawDataDirty;
		const bool needsFullUpload = m_scene.persistentDrawData.size() != m_peerVisibility.m_visibilityInputs.objectCount || m_scene.persistentDrawData.
			empty()
			|| m_scene.dirtyPersistentDrawIndices.empty() || resetPreviousTransforms;
		if (needsFullUpload)
		{
			m_scene.persistentDrawData.assign(m_peerVisibility.m_visibilityInputs.objectCount, shaderio::DrawUniforms{});
		}

		const auto updateDrawPayload = [this](uint32_t drawIndex)
		{
			if (drawIndex >= m_scene.persistentDrawData.size())
			{
				return;
			}

			MeshHandle meshHandle = kNullMeshHandle;
			if (!tryGetMeshHandleForDrawIndex(drawIndex, meshHandle))
			{
				m_scene.persistentDrawData[drawIndex] = shaderio::DrawUniforms{};
				return;
			}

			const MeshRecord* mesh = nullptr;
			if (mesh == nullptr) mesh = m_geometryFeature.sceneMeshPool.tryGet(meshHandle);
			if (mesh == nullptr)
			{
				m_scene.persistentDrawData[drawIndex] = shaderio::DrawUniforms{};
				return;
			}

			const SceneDrawIndex::PersistentDrawIdentity* drawIdentity =
				drawIndex < m_scene.draws.identities.size() ? &m_scene.draws.identities[drawIndex] : nullptr;
			uint32_t drawRecordIndex =
				drawIdentity != nullptr ? drawIdentity->drawRecordIndex : UINT32_MAX;
			const std::vector<SceneUploadResult::SceneDrawRecord>* drawRecords =
				&m_scene.sceneDrawRecords;
			const SceneUploadResult::SceneDrawRecord* drawRecord =
				drawRecordIndex < drawRecords->size()
					? &(*drawRecords)[drawRecordIndex] : nullptr;
			const SubmittedTransformHistory* transformHistory =
				drawRecordIndex < m_reconstructionFeature.history.transforms.size()
					? &m_reconstructionFeature.history.transforms[drawRecordIndex]
					: nullptr;
			const MaterialHandle drawMaterialHandle =
				drawRecord != nullptr ? drawRecord->materialHandle : kNullMaterialHandle;
			const RasterTypes::MaterialTextureIndices drawMaterialTextures =
				drawMaterialHandle.isNull()
					? RasterTypes::MaterialTextureIndices{}
					: m_assets.getMaterialTextureIndices(drawMaterialHandle, m_scene.upload.active);
			shaderio::DrawUniforms drawData{};
			drawData.modelMatrix = transformHistory != nullptr
				                       ? transformHistory->currentWorldTransform
				                       : (drawRecord != nullptr ? drawRecord->worldTransform : mesh->transform);
			drawData.prevModelMatrix = transformHistory != nullptr
				                           ? transformHistory->previousWorldTransform
				                           : drawData.modelMatrix;
			const MeshRecord* materialSource = mesh;
			drawData.baseColorFactor = drawMaterialHandle.isNull()
			                           ? mesh->baseColorFactor
			                           : m_assets.getMaterialBaseColorFactor(drawMaterialHandle);
			drawData.baseColorTextureIndex = drawMaterialHandle.isNull()
				                                 ? mesh->baseColorTextureIndex
				                                 : drawMaterialTextures.baseColor;
			drawData.normalTextureIndex = drawMaterialHandle.isNull()
				                              ? mesh->normalTextureIndex
				                              : drawMaterialTextures.normal;
			drawData.metallicRoughnessTextureIndex = drawMaterialHandle.isNull()
				                                         ? mesh->metallicRoughnessTextureIndex
				                                         : drawMaterialTextures.metallicRoughness;
			drawData.occlusionTextureIndex = drawMaterialHandle.isNull()
				                                 ? mesh->occlusionTextureIndex
				                                 : drawMaterialTextures.occlusion;
			drawData.emissiveTextureIndex = drawMaterialHandle.isNull()
				? mesh->emissiveTextureIndex : drawMaterialTextures.emissive;
			drawData.metallicFactor = drawMaterialHandle.isNull()
				? mesh->metallicFactor : drawMaterialTextures.metallicFactor;
			drawData.roughnessFactor = drawMaterialHandle.isNull()
				? mesh->roughnessFactor : drawMaterialTextures.roughnessFactor;
			drawData.normalScale = drawMaterialHandle.isNull()
				? mesh->normalScale : drawMaterialTextures.normalScale;
			drawData.occlusionStrength = drawMaterialHandle.isNull()
				? mesh->occlusionStrength : drawMaterialTextures.occlusionStrength;
			drawData.emissiveFactor = drawMaterialHandle.isNull()
				? mesh->emissiveFactor
				: glm::vec4(drawMaterialTextures.emissiveFactor, drawMaterialTextures.transmissionFactor);
			drawData.materialWorkflow = mesh->materialWorkflow;
			drawData.alphaMode = drawMaterialHandle.isNull()
				                     ? materialSource->alphaMode
				                     : drawMaterialTextures.alphaMode;
			drawData.alphaCutoff = drawMaterialHandle.isNull()
			                       ? materialSource->alphaCutoff
			                       : drawMaterialTextures.alphaCutoff;
			if (m_materialPreview &&
			    m_materialPreview->valid() &&
			    drawRecord != nullptr &&
			    drawRecord->materialIndex ==
			        m_materialPreview->materialIndex)
			{
				if (m_materialPreview->baseColorOverridden)
					drawData.baseColorFactor = glm::vec4(
						m_materialPreview->baseColor[0],
						m_materialPreview->baseColor[1],
						m_materialPreview->baseColor[2],
						m_materialPreview->baseColor[3]);
				if (m_materialPreview->metallic)
					drawData.metallicFactor = *m_materialPreview->metallic;
				if (m_materialPreview->roughness)
					drawData.roughnessFactor = *m_materialPreview->roughness;
				if (m_materialPreview->emissiveColor)
					drawData.emissiveFactor = glm::vec4(
						(*m_materialPreview->emissiveColor)[0],
						(*m_materialPreview->emissiveColor)[1],
						(*m_materialPreview->emissiveColor)[2], drawData.emissiveFactor.w);
				if (m_materialPreview->alphaCutoff)
					drawData.alphaCutoff = *m_materialPreview->alphaCutoff;
				if (m_materialPreview->normalScale)
					drawData.normalScale = *m_materialPreview->normalScale;
				if (m_materialPreview->occlusionStrength)
					drawData.occlusionStrength = *m_materialPreview->occlusionStrength;
			}
			m_scene.persistentDrawData[drawIndex] = drawData;
		};

		std::vector<DirtyRange> dirtyRanges;
		if (needsFullUpload)
		{
			for (uint32_t drawIndex = 0; drawIndex < static_cast<uint32_t>(m_scene.persistentDrawData.size()); ++drawIndex)
			{
				updateDrawPayload(drawIndex);
			}
		}
		else
		{
			dirtyRanges = buildPersistentDrawDirtyRanges();
			for (const DirtyRange& range : dirtyRanges)
			{
				for (uint32_t drawIndex = range.first; drawIndex < range.first + range.count; ++drawIndex)
				{
					updateDrawPayload(drawIndex);
				}
			}
		}

		const uint32_t frameCount = m_submission.getFrameResourceCount();
		ASSERT(frameCount > 0u, "Persistent draw upload state requires a non-empty frame ring");
		if (frameCount == 0u)
		{
			return;
		}
		m_persistentDrawFrameUploads.resize(frameCount);
		if (needsFullUpload)
		{
			for (PersistentDrawFrameUploadState& frameUpload : m_persistentDrawFrameUploads)
			{
				frameUpload.fullUploadPending = true;
				frameUpload.dirtyRanges.clear();
			}
		}
		else if (!dirtyRanges.empty())
		{
			const auto mergeDirtyRanges = [](std::vector<DirtyRange>& pendingRanges,
			                                 const std::vector<DirtyRange>& incomingRanges)
			{
				pendingRanges.insert(pendingRanges.end(), incomingRanges.begin(), incomingRanges.end());
				std::sort(pendingRanges.begin(), pendingRanges.end(), [](const DirtyRange& lhs, const DirtyRange& rhs)
				{
					return lhs.first < rhs.first;
				});

				size_t mergedCount = 0;
				for (const DirtyRange range : pendingRanges)
				{
					if (range.count == 0u)
					{
						continue;
					}
					if (mergedCount == 0u)
					{
						pendingRanges[mergedCount++] = range;
						continue;
					}

					DirtyRange& merged = pendingRanges[mergedCount - 1u];
					const uint64_t mergedEnd = static_cast<uint64_t>(merged.first) + merged.count;
					const uint64_t rangeEnd = static_cast<uint64_t>(range.first) + range.count;
					if (static_cast<uint64_t>(range.first) <= mergedEnd)
					{
						merged.count = static_cast<uint32_t>(std::max(mergedEnd, rangeEnd) - merged.first);
					}
					else
					{
						pendingRanges[mergedCount++] = range;
					}
				}
				pendingRanges.resize(mergedCount);
			};

			for (PersistentDrawFrameUploadState& frameUpload : m_persistentDrawFrameUploads)
			{
				if (!frameUpload.fullUploadPending)
				{
					mergeDirtyRanges(frameUpload.dirtyRanges, dirtyRanges);
				}
			}
		}
		bool hasMotionPreviousTransforms = false;
		if (m_scene.upload.index && m_scene.upload.active == &m_scene.upload.storage &&
		    m_scene.upload.storage.runtimeTopology == m_scene.topology)
			hasMotionPreviousTransforms = !m_scene.upload.changedDraws.empty();
		else
		{
			for (const SubmittedTransformHistory& history : m_reconstructionFeature.history.transforms)
				hasMotionPreviousTransforms = hasMotionPreviousTransforms || history.updatedSinceLastSubmit;
		}
		m_scene.previousTransformResetPending = hasMotionPreviousTransforms && !resetPreviousTransforms;
		m_scene.persistentDrawDataDirty = false;
		m_scene.dirtyPersistentDrawIndices.clear();
	}

	void SceneUpdates::uploadPersistentDrawData(uint32_t frameIndex)
	{
		VKDEMO_CPU_SCOPE("Renderer.UploadPersistentDrawData");
		if (!m_peerVisibility.m_visibilityInputs.usePersistentCullingObjects)
		{
			return;
		}

		ASSERT(frameIndex == m_deviceState.getCurrentFrameIndexHint(),
		       "Persistent draw uploads must target the authoritative current frame slot");
		const uint32_t frameCount = m_submission.getFrameResourceCount();
		ASSERT(frameCount > 0u && frameIndex < frameCount,
		       "Persistent draw uploads must target the authoritative frame ring");
		if (frameCount == 0u || frameIndex >= frameCount)
		{
			return;
		}
		m_persistentDrawFrameUploads.resize(frameCount);
		ASSERT(frameIndex < m_persistentDrawFrameUploads.size(),
		       "Persistent draw upload state must match the FrameSubmission frame ring");

		PersistentDrawFrameUploadState& frameUpload = m_persistentDrawFrameUploads[frameIndex];
		if (m_scene.persistentDrawData.empty())
		{
			frameUpload.fullUploadPending = false;
			frameUpload.dirtyRanges.clear();
			return;
		}

		if (frameUpload.fullUploadPending)
		{
			m_streams.uploadMDIDrawData(frameIndex, m_scene.persistentDrawData);
			m_streams.uploadGBufferMDIDrawData(frameIndex, m_scene.persistentDrawData);
			m_streams.uploadDepthMDIDrawData(frameIndex, m_scene.persistentDrawData);
		}
		else
		{
			for (const DirtyRange& range : frameUpload.dirtyRanges)
			{
				if (range.first >= m_scene.persistentDrawData.size())
				{
					continue;
				}
				const uint32_t safeCount = std::min<uint32_t>(
					range.count, static_cast<uint32_t>(m_scene.persistentDrawData.size()) - range.first);
				const std::span<const shaderio::DrawUniforms> drawRange{
					m_scene.persistentDrawData.data() + range.first, safeCount
				};
				m_streams.uploadMDIDrawDataRange(frameIndex, range.first, drawRange);
				m_streams.uploadGBufferMDIDrawDataRange(frameIndex, range.first, drawRange);
				m_streams.uploadDepthMDIDrawDataRange(frameIndex, range.first, drawRange);
			}
		}

		frameUpload.fullUploadPending = false;
		frameUpload.dirtyRanges.clear();
	}

	void SceneUpdates::refreshSceneView()
	{
		VKDEMO_CPU_SCOPE("Renderer.RefreshSceneView");
        m_data.m_textureFeedback=m_assets.textureFeedback();
		m_data.m_sceneView.gpuSceneObjectBufferAddress = m_scene.registry.getBufferAddress();
		m_peerVisibility.m_visibilityInputs.gpuCullObjectBufferAddress = m_scene.registry.getCullBufferAddress();
		m_peerVisibility.m_visibilityInputs.gpuCullObjectBuffer = m_scene.registry.getCullBufferHandle();
		m_peerVisibility.m_visibilityInputs.gpuCullSceneObjectBuffer = m_scene.registry.getBufferHandle();
		m_peerVisibility.m_visibilityInputs.gpuCullMeshletBuffer = {};
		// The cluster draw path needs the meshlet buffers, which are global. Rebuild them when
		// the published generation changes, then expose them through the scene view so the
		// culling shader sees a cluster-level cull object stream.
		bool meshletViewActive = false;
		const std::span<const shaderio::GPUCullObject> overlayObjects = std::span<const shaderio::GPUCullObject>{m_scene.registry.getOverlayObjects()};
		m_peerVisibility.m_visibilityInputs.objectCount = m_scene.registry.getObjectCount();
		m_peerVisibility.m_visibilityInputs.overlayObjects = overlayObjects.empty() ? nullptr : overlayObjects.data();
		m_peerVisibility.m_visibilityInputs.overlayObjectCount = static_cast<uint32_t>(overlayObjects.size());
		if (m_peerVisibility.m_visibilityInputs.overlayObjectCount > m_peerVisibility.m_visibilityInputs.objectCount)
		{
			m_peerVisibility.m_visibilityInputs.overlayObjectCount = m_peerVisibility.m_visibilityInputs.objectCount;
		}
		m_peerVisibility.m_visibilityInputs.usePersistentCullingObjects =
			m_peerVisibility.m_visibilityInputs.gpuCullObjectBuffer.isValid() && m_peerVisibility.m_visibilityInputs.objectCount > 0;
		if (std::getenv("MGIP_DISABLE_GPU_CULL") != nullptr)
		{
			m_peerVisibility.m_visibilityInputs.usePersistentCullingObjects = false; // DIAG: classic draw path
		}
		m_peerVisibility.m_visibilityInputs.authority = m_peerVisibility.m_visibilityInputs.usePersistentCullingObjects
			                        ? RenderSceneAuthority::persistentCullObjects
			                        : RenderSceneAuthority::none;
		m_peerVisibility.m_visibilityInputs.indirectSource = m_peerVisibility.m_visibilityInputs.usePersistentCullingObjects
			                             ? IndirectSourceKind::gpuCullingOpaqueIndirect
			                             : IndirectSourceKind::none;
		m_peerVisibility.m_visibilityInputs.indirectCommandStride =
			m_peerVisibility.m_visibilityInputs.usePersistentCullingObjects ? m_streams.getGPUCullingIndirectCommandStride() : 0;
		// stream, otherwise the culling shader never enables meshlet culling.
		if (m_geometryFeature.enableExperimentalMeshletPath &&
			m_geometryFeature.meshletBuffer.getMeshletCount() > 0u
			&& m_geometryFeature.meshletBuffer.getMeshletCullObjectBuffer().isValid())
		{
			m_peerVisibility.m_visibilityInputs.gpuCullObjectBufferAddress = m_geometryFeature.meshletBuffer.getMeshletCullObjectAddress();
			m_peerVisibility.m_visibilityInputs.gpuCullObjectBuffer = m_geometryFeature.meshletBuffer.getMeshletCullObjectBuffer();
			m_peerVisibility.m_visibilityInputs.gpuCullMeshletBuffer = m_geometryFeature.meshletBuffer.getMeshletDataBuffer();
			m_peerVisibility.m_visibilityInputs.objectCount = m_geometryFeature.meshletBuffer.getMeshletCount();
			m_peerVisibility.m_visibilityInputs.overlayObjects = m_geometryFeature.meshletCullObjectsCpu.empty() ? nullptr : m_geometryFeature.meshletCullObjectsCpu.data();
			m_peerVisibility.m_visibilityInputs.overlayObjectCount = static_cast<uint32_t>(m_geometryFeature.meshletCullObjectsCpu.size());
			m_peerVisibility.m_visibilityInputs.usePersistentCullingObjects = true;
			if (std::getenv("MGIP_MESHLET_TRACE") != nullptr)
			{
				static int logged = 0;
				if (logged < 3)
				{
					++logged;
					LOGI("[MeshletTrace] clusters=%u cpuObjects=%zu", m_geometryFeature.meshletBuffer.getMeshletCount(),
					     m_geometryFeature.meshletCullObjectsCpu.size());
					for (size_t i = 0; i < m_geometryFeature.meshletCullObjectsCpu.size() && i < 4u; ++i)
					{
						const auto& o = m_geometryFeature.meshletCullObjectsCpu[i];
						LOGI("[MeshletTrace]   cluster[%zu] indexCount=%u firstIndex=%u vertexOffset=%d "
						     "sphere=(%.2f,%.2f,%.2f) r=%.2f flags=%u",
						     i, o.indexCount, o.firstIndex, o.vertexOffset, o.sphereCenterRadius.x,
						     o.sphereCenterRadius.y, o.sphereCenterRadius.z, o.sphereCenterRadius.w,
						     o.flags);
					}
				}
			}
			m_peerVisibility.m_visibilityInputs.authority = RenderSceneAuthority::persistentCullObjects;
			m_peerVisibility.m_visibilityInputs.indirectSource = IndirectSourceKind::gpuCullingOpaqueIndirect;
			m_peerVisibility.m_visibilityInputs.indirectCommandStride = m_streams.getGPUCullingIndirectCommandStride();
		}
		m_data.m_sceneView.meshHandles = m_scene.upload.active != nullptr && !m_scene.upload.active->meshes.empty()
			                          ? m_scene.upload.active->meshes.data()
			                          : nullptr;
		m_data.m_sceneView.meshHandleCount =
			m_scene.upload.active != nullptr ? static_cast<uint32_t>(m_scene.upload.active->meshes.size()) : 0;
		if (std::getenv("MGIP_MESHLET_TRACE") != nullptr)
		{
			LOGI("[MeshletTrace] activeUpload=%d meshHandles=%u drawMeshHandles=%zu "
			     "drawCount=%u",
			     m_scene.upload.active != nullptr ? 1 : 0,
			     m_scene.upload.active != nullptr ? static_cast<unsigned>(m_scene.upload.active->meshes.size()) : 0u,
			     m_scene.upload.active != nullptr ? m_scene.upload.active->drawMeshHandles.size() : 0u,
			     m_scene.upload.active != nullptr
			         ? static_cast<unsigned>(m_scene.upload.active->drawMeshHandles.size()) : 0u);
		}
		m_data.m_sceneView.drawMeshHandles = m_scene.upload.active != nullptr && !m_scene.upload.active->drawMeshHandles.empty()
			                              ? m_scene.upload.active->drawMeshHandles.data()
			                              : nullptr;
		m_data.m_sceneView.drawMeshHandleCount =
			m_scene.upload.active != nullptr ? static_cast<uint32_t>(m_scene.upload.active->drawMeshHandles.size()) : 0;
		m_data.m_sceneView.shadowCasterMeshIndices =
			m_scene.upload.active != nullptr && !m_scene.upload.active->shadowCasterIndices.empty()
				? m_scene.upload.active->shadowCasterIndices.data()
				: nullptr;
		m_data.m_sceneView.shadowCasterCount =
			m_scene.upload.active != nullptr
				? static_cast<uint32_t>(m_scene.upload.active->shadowCasterIndices.size())
				: 0;
		const SceneUploadResult* shadowPackedSource = m_scene.upload.active;
		m_data.m_sceneView.shadowPackedVertexBuffer =
			shadowPackedSource != nullptr ? shadowPackedSource->shadowPackedVertexBuffer.buffer : rhi::BufferHandle{};
		m_data.m_sceneView.shadowPackedIndexBuffer =
			shadowPackedSource != nullptr ? shadowPackedSource->shadowPackedIndexBuffer.buffer : rhi::BufferHandle{};
		m_shadowFeature.shadowPackedVertexBufferRHI =
			shadowPackedSource != nullptr
				? shadowPackedSource->shadowPackedVertexBuffer.buffer
				: rhi::BufferHandle{};
		m_shadowFeature.shadowPackedIndexBufferRHI =
			shadowPackedSource != nullptr
				? shadowPackedSource->shadowPackedIndexBuffer.buffer
				: rhi::BufferHandle{};
		m_data.m_sceneView.shadowPackedMeshes =
			shadowPackedSource != nullptr && !shadowPackedSource->shadowPackedMeshes.empty()
				? shadowPackedSource->shadowPackedMeshes.data()
				: nullptr;
		m_data.m_sceneView.shadowPackedMeshCount =
			shadowPackedSource != nullptr
				? static_cast<uint32_t>(shadowPackedSource->shadowPackedMeshes.size())
				: 0;
        if(const auto& pages=m_geometryFeature.streamed) {
            auto& inputs=m_peerVisibility.m_visibilityInputs;
            inputs.gpuCullObjectBufferAddress=m_submission.getRHIDevice().getBufferGpuAddress(pages.cull);
            inputs.gpuCullObjectBuffer=pages.cull;
            inputs.overlayObjects=pages.objects.data();
            inputs.objectCount=inputs.overlayObjectCount=uint32_t(pages.objects.size());
            m_shadowFeature.shadowPackedVertexBufferRHI=pages.arena;
            m_shadowFeature.shadowPackedIndexBufferRHI=pages.arena;
            m_data.m_sceneView.shadowPackedVertexBuffer=pages.arena;
            m_data.m_sceneView.shadowPackedIndexBuffer=pages.arena;
            m_data.m_sceneView.shadowPackedMeshes=pages.shadows.data();
            m_data.m_sceneView.shadowPackedMeshCount=uint32_t(pages.shadows.size());
        }
		m_data.m_sceneView.shadowContentVersion = m_shadowFeature.shadowContentVersion;
		m_data.m_sceneView.sceneBoundsMin = glm::vec3(0.0f);
		m_data.m_sceneView.sceneBoundsMax = glm::vec3(0.0f);
		m_data.m_sceneView.sceneBoundsValid = false;
		m_data.m_frameTargets.surface.sceneDepthFormat = m_sceneTargets.getSceneDepthFormat();
		m_data.m_frameTargets.surface.sceneDepthImage = m_sceneTargets.getSceneDepthImage();
		m_data.m_frameTargets.surface.sceneDepthView = m_sceneTargets.getSceneDepthImageView();
		m_data.m_frameTargets.surface.sceneDepthExtent = m_sceneTargets.getSceneExtent();
		for (uint32_t i = 0; i < kPackedGBufferTargetCount; ++i)
		{
			m_data.m_frameTargets.surface.gbufferImages[i] = m_sceneTargets.getSceneGBufferImage(i);
			m_data.m_frameTargets.surface.gbufferViews[i] = m_sceneTargets.getSceneGBufferImageView(i);
		}
		m_data.m_frameTargets.surface.outputImage = m_sceneTargets.getOutputTextureImage();
		m_data.m_frameTargets.surface.outputView = m_sceneTargets.getOutputTextureView();
		m_data.m_frameTargets.surface.sceneColorHdrImage = m_sceneTargets.getSceneColorHdrImage();
		m_data.m_frameTargets.surface.sceneColorHdrView = m_sceneTargets.getSceneColorHdrView();
		m_postProcessFeature.postProcessTargets.bloomHalfView = m_sceneTargets.getBloomHalfView();
		m_postProcessFeature.postProcessTargets.bloomQuarterView = m_sceneTargets.getBloomQuarterView();
		m_postProcessFeature.postProcessTargets.bloomEighthView = m_sceneTargets.getBloomEighthView();
		m_postProcessFeature.postProcessTargets.bloomSixteenthView = m_sceneTargets.getBloomSixteenthView();
		m_postProcessFeature.postProcessTargets.bloomThirtySecondView = m_sceneTargets.getBloomThirtySecondView();
		m_postProcessFeature.postProcessTargets.bloomUpsampleSixteenthView = m_sceneTargets.getBloomUpsampleSixteenthView();
		m_postProcessFeature.postProcessTargets.bloomUpsampleEighthView = m_sceneTargets.getBloomUpsampleEighthView();
		m_postProcessFeature.postProcessTargets.bloomUpsampleQuarterView = m_sceneTargets.getBloomUpsampleQuarterView();
		m_postProcessFeature.postProcessTargets.bloomOutputView = m_sceneTargets.getBloomOutputView();
		m_postProcessFeature.postProcessTargets.colorGradingLutView = m_sceneTargets.getColorGradingLutView();
		m_data.m_frameTargets.temporal.velocityImage = m_sceneTargets.getVelocityImage();
		m_data.m_frameTargets.temporal.velocityView = m_sceneTargets.getVelocityView();
		m_data.m_frameTargets.temporal.sceneColorHistoryReadImage = m_sceneTargets.getSceneColorHistoryImage(1);
		m_data.m_frameTargets.temporal.sceneColorHistoryReadView = m_sceneTargets.getSceneColorHistoryView(1);
		m_data.m_frameTargets.temporal.sceneColorHistoryWriteImage = m_sceneTargets.getSceneColorHistoryImage(0);
		m_data.m_frameTargets.temporal.sceneColorHistoryWriteView = m_sceneTargets.getSceneColorHistoryView(0);
		if (m_scene.upload.active != nullptr)
		{
			glm::vec3 boundsMin(std::numeric_limits<float>::max());
			glm::vec3 boundsMax(std::numeric_limits<float>::lowest());
			bool boundsValid = false;

			const std::vector<SceneUploadResult::SceneDrawRecord>& drawRecords =
					m_scene.sceneDrawRecords;
			if (!m_scene.sceneDrawRecords.empty() || !drawRecords.empty())
			{
				for (const SceneUploadResult::SceneDrawRecord& drawRecord : drawRecords)
				{
					includeBoundsSphere(boundsMin, boundsMax, boundsValid, drawRecord.boundsSphere);
				}
			}

			if (!boundsValid && !m_scene.upload.active->shadowPackedMeshes.empty())
			{
				for (const ShadowPackedMesh& packedMesh : m_scene.upload.active->shadowPackedMeshes)
				{
					includeBoundsSphere(boundsMin, boundsMax, boundsValid, packedMesh.boundsSphere);
				}
			}

			if (!boundsValid)
			{
				for (const MeshHandle meshHandle : m_scene.upload.active->meshes)
				{
					const MeshRecord* mesh = nullptr;
					if (mesh == nullptr) mesh = m_geometryFeature.sceneMeshPool.tryGet(meshHandle);
					if (mesh == nullptr)
					{
						continue;
					}
					includeMeshBounds(boundsMin, boundsMax, boundsValid, *mesh);
				}
			}

			if (boundsValid)
			{
				m_data.m_sceneView.sceneBoundsMin = boundsMin;
				m_data.m_sceneView.sceneBoundsMax = boundsMax;
				m_data.m_sceneView.sceneBoundsValid = true;
			}
		}
		auto& activeRegistry = m_scene.registry;
		m_data.m_runtimeStats.logicalScene = activeRegistry.logicalTotals();
		m_data.m_runtimeStats.sceneTopologyVersion = m_scene.topology;
		m_data.m_runtimeStats.lastSceneUpload = activeRegistry.lastUpload();
		m_data.m_runtimeStats.objectCount = m_peerVisibility.m_visibilityInputs.objectCount;
		m_data.m_runtimeStats.authority = m_peerVisibility.m_visibilityInputs.authority;
		m_data.m_runtimeStats.indirectSource = m_peerVisibility.m_visibilityInputs.indirectSource;
		m_data.m_runtimeStats.indirectCommandStride = m_peerVisibility.m_visibilityInputs.indirectCommandStride;
		m_data.m_runtimeStats.usesPersistentCullObjects = m_peerVisibility.m_visibilityInputs.usePersistentCullingObjects;
		m_data.m_runtimeStats.meshletCount = m_geometryFeature.enableExperimentalMeshletPath ? m_geometryFeature.meshletBuffer.getMeshletCount() : 0u;
		m_data.m_runtimeStats.ownsFullRenderChain = true;
		m_data.m_runtimeStats.ownsHiZVisibilityChain = false;
		m_data.m_runtimeStats.hiZGeneration = 0;
		const HiZDepthPyramid::MobilePolicy& hiZPolicy = m_surfaceFeature.hiZDepthPyramid.getMobilePolicy();
		const rhi::Extent2D hiZSourceExtent = m_surfaceFeature.hiZDepthPyramid.getSourceExtent();
		const rhi::Extent2D hiZPyramidExtent = m_surfaceFeature.hiZDepthPyramid.getExtent();
		m_data.m_runtimeStats.hiZDiagnostics = HiZDiagnostics{
			.sourceWidth = hiZSourceExtent.width,
			.sourceHeight = hiZSourceExtent.height,
			.pyramidWidth = hiZPyramidExtent.width,
			.pyramidHeight = hiZPyramidExtent.height,
			.mipCount = m_surfaceFeature.hiZDepthPyramid.getMipCount(),
			.fullMipCount = m_surfaceFeature.hiZDepthPyramid.getFullMipCount(),
			.policyDownsampleDivisor = hiZPolicy.downsampleDivisor,
			.policyMaxMipCount = hiZPolicy.maxMipCount,
			.policyMinMipSize = hiZPolicy.minMipSize,
			.estimatedMemoryBytes = m_surfaceFeature.hiZDepthPyramid.getEstimatedMemoryBytes(),
			.generation = m_surfaceFeature.hiZDepthPyramid.getGenerationCount(),
			.valid = m_surfaceFeature.hiZDepthPyramid.isValid(),
			.boundForGpuCulling = false,
			.depthEpsilon = kHiZDepthEpsilon,
			.conservativeRadiusScale = kHiZConservativeRadiusScale,
			.conservativeRadiusBias = kHiZConservativeRadiusBias,
			.nearRejectEpsilon = kHiZNearRejectEpsilon,
			.largeObjectFootprintThreshold = kHiZLargeObjectFootprintThreshold,
			.fastCameraFallbackDistance = kHiZFastCameraFallbackDistance,
			.cameraDeltaDistance = m_reconstructionFeature.history.frame.lastHiZCameraDeltaDistance,
			.fastCameraFallbackTriggered = m_reconstructionFeature.history.frame.lastHiZFastCameraFallbackTriggered,
		};
	}

} // namespace demo

namespace demo
{
	void SceneUpdates::applyMaterialPreview(const std::optional<MaterialPreview>& preview)
	{
		if (m_materialPreview == preview) return;
		const auto previous = m_materialPreview;
		m_materialPreview = preview;
		// An already pending full upload must not be narrowed to the preview material.
		if (m_scene.persistentDrawDataDirty && m_scene.dirtyPersistentDrawIndices.empty()) return;
		m_scene.persistentDrawDataDirty = true;
		const auto matches = [](const auto& value, uint32_t material) {
			return value && value->valid() && value->materialIndex == material;
		};
		for (uint32_t i = 0; i < m_scene.sceneDrawRecords.size(); ++i)
		{
			const auto material = m_scene.sceneDrawRecords[i].materialIndex;
			if (matches(previous, material) || matches(preview, material)) markPersistentDrawDirty(i);
		}
	}
}
