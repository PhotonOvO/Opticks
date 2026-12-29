#include "GPUSceneBuilder.h"
#include "SceneAssetResources.h"
#include "../frame/FrameOperations.h"
#include "../../core/ProfilerMarkers.h"
#include "SceneUploadMath.h"
#include "../../loader/GltfLoader.h"
#include "SceneUploadPlan.h"
#include "SceneUploadPlanner.h"
#include "../../scene/TransformSystem.h"
#include "../resources/UploadUtils.h"
#include "../resources/BatchUploadContext.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <utility>

namespace demo
{

	GPUGeometryMaterialDB::MaterialResolve IndirectLighting::resolveRTMaterialForDraw(
		const SceneUploadResult::SceneDrawRecord& drawRecord, const MeshRecord& mesh,
		const SceneUploadResult* upload) const
	{
		GPUGeometryMaterialDB::MaterialResolve out{};
		if (!drawRecord.materialHandle.isNull())
		{
			const RasterTypes::MaterialTextureIndices mat =
				m_assets.getMaterialTextureIndices(drawRecord.materialHandle, upload);
			out.baseColorFactor = m_assets.getMaterialBaseColorFactor(drawRecord.materialHandle);
			out.emissiveFactor = glm::vec4(mat.emissiveFactor, mat.transmissionFactor);
			out.metallicFactor = mat.metallicFactor;
			out.layers = mat.layers;
			out.roughnessFactor = mat.roughnessFactor;
			out.normalScale = mat.normalScale;
			out.occlusionStrength = mat.occlusionStrength;
			out.alphaCutoff = mat.alphaCutoff;
			out.alphaMode = mat.alphaMode;
			out.materialWorkflow = mesh.materialWorkflow;
			out.baseColorTextureIndex = mat.baseColor;
			out.normalTextureIndex = mat.normal;
			out.metallicRoughnessTextureIndex = mat.metallicRoughness;
			out.occlusionTextureIndex = mat.occlusion;
			out.emissiveTextureIndex = mat.emissive;
		}
		else
		{
			out.baseColorFactor = mesh.baseColorFactor;
			out.emissiveFactor = mesh.emissiveFactor;
			out.metallicFactor = mesh.metallicFactor;
			out.roughnessFactor = mesh.roughnessFactor;
			out.normalScale = mesh.normalScale;
			out.occlusionStrength = mesh.occlusionStrength;
			out.alphaCutoff = mesh.alphaCutoff;
			out.alphaMode = mesh.alphaMode;
			out.materialWorkflow = mesh.materialWorkflow;
			out.baseColorTextureIndex = mesh.baseColorTextureIndex;
			out.normalTextureIndex = mesh.normalTextureIndex;
			out.metallicRoughnessTextureIndex = mesh.metallicRoughnessTextureIndex;
			out.occlusionTextureIndex = mesh.occlusionTextureIndex;
			out.emissiveTextureIndex = mesh.emissiveTextureIndex;
		}
		return out;
	}

	std::vector<rhi::TextureViewHandle> IndirectLighting::rtTextureViews() const
	{
		// Preserve raster descriptor indices, including holes occupied by safe placeholder views.
		std::vector<rhi::TextureViewHandle> views;
		for (const auto& write : m_assets.m_sceneAssets->buildWrites())
		{
			if (write.textureView.isNull() || write.arrayElement >= GPUGeometryMaterialDB::kMaxBindlessMaterialTextures)
				continue;
			if (views.size() <= write.arrayElement) views.resize(write.arrayElement + 1u);
			views[write.arrayElement] = write.textureView;
		}
		return views;
	}

	bool IndirectLighting::frontierRays(FrontierRayInput& out) const
	{
		if (!m_rays || !m_scene.upload.active) return false;
		const auto& live=m_scene.upload.storage;
		out = {};
		out.scene=&m_rays->scene;
		out.topology=m_scene.topology;
		out.views=rtTextureViews();
		for (const auto& rec : live.drawRecords)
		{
			auto* mesh=m_peerScene.getMeshPool().tryGet(rec.meshHandle);
			if (!mesh) return false;
			out.materials.push_back(resolveRTMaterialForDraw(rec, *mesh, &live));
			out.dynamic.push_back(mesh->deformable);
		}
		return true;
	}

	void IndirectLighting::ensureRayTracingScene()
	{
		if (!needsRayTracingScene()) return;
		if (!m_rays || !m_scene.upload.active) throw std::runtime_error("Ray tracing requires a published scene");
		if (m_rays->scene.topology == m_scene.topology && m_rays->scene.asManager.isValid()) return;
		if (!rebuildRayTracingScene(*m_scene.upload.active, "frame boundary"))
			throw std::runtime_error("Failed to build ray tracing scene");
	}

	bool IndirectLighting::rebuildRayTracingScene(const SceneUploadResult& upload,
	                                                const char* logTag)
	{
		if (!needsRayTracingScene())
		{
			return false;
		}
		const SceneUploadResult* uploadRef = &upload;
		const std::function<const MeshRecord*(MeshHandle)> meshLookup =
			[this](MeshHandle h) -> const MeshRecord*
		{
			return m_peerScene.getMeshPool().tryGet(h);
		};
		const std::function<GPUGeometryMaterialDB::MaterialResolve(
			const SceneUploadResult::SceneDrawRecord&, const MeshRecord&)> materialLookup =
			[this, uploadRef](const SceneUploadResult::SceneDrawRecord& rec,
			                  const MeshRecord& mesh) -> GPUGeometryMaterialDB::MaterialResolve
		{
			return resolveRTMaterialForDraw(rec, mesh, uploadRef);
		};
		if (!m_rays) return false;
		m_peerScene.waitForRuntimeSceneReaders();
		const RTSceneFeature::Upload executeUpload = [this](auto record) {
			return m_submission.m_runtime.uploadManager.execute(record);
		};
		const auto views=rtTextureViews();
		const bool rtBuilt = m_rays->scene.rebuild(m_submission.getRHIDevice(), executeUpload, upload.drawRecords,
			meshLookup, materialLookup, m_peerScene.getMeshPool().getSharedVertexBufferRHIHandle(),
			m_peerScene.getMeshPool().getSharedIndexBufferRHIHandle(), views);
		LOGI("[SceneRT] %s rebuilt=%d tlasID=%llu draws=%zu", logTag, rtBuilt ? 1 : 0,
		     static_cast<unsigned long long>(m_rays->scene.asManager.getTlasGpuId(m_submission.getRHIDevice())),
		     upload.drawRecords.size());
		m_rays->scene.topology = rtBuilt ? m_scene.topology : 0;
		return rtBuilt;
	}


	void SceneUpdates::rebuildRenderScene(const GltfModel& model, const GltfUploadResult& uploadResult,
	                                              rhi::CommandBuffer& cmd)
	{
		VKDEMO_CPU_SCOPE("Renderer.RebuildGltfScene");
		m_scene.upload.active = &uploadResult;

		GPUSceneBuilder builder{m_geometryFeature, m_scene.draws, m_scene.registry, m_data.m_runtimeStats};
		finishSceneBuild(cmd, builder.build(model, uploadResult));
	}




	void SceneUpdates::commitSubmittedSceneTransformHistory()
	{
		if (m_scene.upload.index && m_scene.upload.active == &m_scene.upload.storage &&
		    m_scene.upload.storage.runtimeTopology == m_scene.topology)
		{
			// Advance motion only for records actually submitted. Queue the same
			// ranges again so a stationary next frame sees zero velocity.
			for (const auto draw : m_scene.upload.changedDraws)
			{
				commitSubmittedTransformHistory(m_reconstructionFeature.history.transforms.at(draw));
				for (const auto i : m_scene.upload.shadowIndices.at(draw))
					commitShadowPackedMeshSubmittedState(m_scene.upload.storage.shadowPackedMeshes[i]);
				markRuntimeDrawDirty(draw);
			}
			m_scene.upload.changedDraws.clear();
			m_scene.previousTransformResetPending = false;
			return;
		}
		m_scene.upload.changedDraws.clear();
		bool committedTransformHistory = false;
		for (SubmittedTransformHistory& history : m_reconstructionFeature.history.transforms)
		{
			if (!history.updatedSinceLastSubmit)
			{
				continue;
			}
			commitSubmittedTransformHistory(history);
			committedTransformHistory = true;
		}
		for (ShadowPackedMesh& packedMesh : m_scene.upload.storage.shadowPackedMeshes)
		{
			commitShadowPackedMeshSubmittedState(packedMesh);
		}
		if (committedTransformHistory)
		{
			for (shaderio::DrawUniforms& drawData : m_scene.persistentDrawData)
			{
				drawData.prevModelMatrix = drawData.modelMatrix;
			}
		}

		if (committedTransformHistory)
		{
			m_scene.previousTransformResetPending = true;
		}
	}

	void SceneUpdates::rebuildRenderScene(const SceneAsset& asset,
	                                              const SceneUploadPlan& plan,
	                                              const SceneUploadResult& uploadResult,
	                                              rhi::CommandBuffer& cmd)
	{
		VKDEMO_CPU_SCOPE("Renderer.RebuildAssetScene");
		m_scene.upload.active = &uploadResult;

		m_scene.sceneDrawRecords = uploadResult.drawRecords;
		m_scene.draws.objectHandleByDrawRecord.assign(m_scene.sceneDrawRecords.size(), kNullGPUSceneObjectHandle);
		m_scene.draws.drawIndexByDrawRecord.assign(m_scene.sceneDrawRecords.size(), UINT32_MAX);
		m_scene.draws.drawIndicesByDrawRecord.assign(m_scene.sceneDrawRecords.size(), {});
		m_reconstructionFeature.history.transforms.clear();
		m_reconstructionFeature.history.transforms.reserve(m_scene.sceneDrawRecords.size());
		for (const SceneUploadResult::SceneDrawRecord& drawRecord : m_scene.sceneDrawRecords)
		{
			m_reconstructionFeature.history.transforms.push_back(makeSubmittedTransformHistory(drawRecord.worldTransform));
		}

		// AS construction runs at the next frame boundary, after this upload submits.
		GPUSceneBuilder builder{m_geometryFeature, m_scene.draws, m_scene.registry, m_data.m_runtimeStats};
		finishSceneBuild(cmd, builder.build(asset, plan, uploadResult));
	}

	void SceneUpdates::clearRenderScene()
	{
		m_scene.upload.clearIndex();
		m_scene.draws.clear();
		if (m_rays) m_rays->scene.refitToken = {};
		advanceSceneTopologyVersion();
		clearShadowPackedBufferMirrors();
		m_scene.registry.clear();
		if (m_geometryFeature.enableExperimentalMeshletPath)
		{
			m_geometryFeature.meshletBuffer.clear();
		}
		m_geometryFeature.meshletDataCpu.clear();
		m_geometryFeature.meshletIndicesCpu.clear();
		m_geometryFeature.meshletCullObjectsCpu.clear();
		m_scene.sceneDrawRecords.clear();
		m_reconstructionFeature.history.transforms.clear();
		m_scene.persistentDrawData.clear();
		m_persistentDrawFrameUploads.clear();
		m_sort.m_visibilitySortInputObjects.clear();
		m_sort.m_visibilitySortInputSceneObjects.clear();
		if (m_surfaceFeature.depthPrepass != nullptr)
		{
			m_surfaceFeature.depthPrepass->setView({});
		}
		if (m_surfaceFeature.gbufferPass != nullptr)
		{
			m_surfaceFeature.gbufferPass->setView({});
		}
		m_data.m_sceneView = {};
		m_peerVisibility.m_visibilityInputs = {};
		m_data.m_frameTargets = {};
		m_postProcessFeature.postProcessTargets = {};
		m_data.m_runtimeStats = {};
		m_scene.upload.active = nullptr;
		m_geometryFeature.meshletUploadDirty = false;
		m_geometryFeature.meshletMetadataFullRewriteDirty = false;
		m_scene.pending = false;
		m_scene.persistentDrawDataDirty = false;
		m_scene.previousTransformResetPending = false;
		m_scene.dirtyPersistentDrawIndices.clear();
		const auto reference = m_reconstructionFeature.history.frame.reference;
		const auto initializedPrimary = m_reconstructionFeature.history.frame.initializedPrimaryHitImage;
		const auto initializedImage = m_reconstructionFeature.history.frame.initializedReferenceImage;
		m_reconstructionFeature.history.frame = {};
		m_reconstructionFeature.history.frame.reference = reference;
		m_reconstructionFeature.history.frame.initializedReferenceImage = initializedImage;
		m_reconstructionFeature.history.frame.initializedPrimaryHitImage = initializedPrimary;
		m_reconstructionFeature.history.invalidateContent();
		m_temporal.syncPostProcessTemporalBindings();
	}

	void SceneUpdates::flushPendingMeshletUpload()
	{
		if (!m_geometryFeature.enableExperimentalMeshletPath || !m_geometryFeature.meshletUploadDirty)
		{
			return;
		}

		// GPUMeshletBuffer owns one persistently mapped GPU-visible allocation shared
		// by every frame slot. FrameSubmission's normal current-slot wait only retires the
		// slot being reused; another slot may still be reading these bytes. Drain all
		// in-flight work before uploadMeshlets rewrites or reallocates the shared buffers.
		m_submission.waitForIdle();
		uploadPendingMeshletsAfterIdle();
	}

	void SceneUpdates::uploadPendingMeshletsAfterIdle()
	{
		if (m_geometryFeature.uploadPendingMeshlets())
			m_data.m_runtimeStats.meshletCount = m_geometryFeature.meshletBuffer.getMeshletCount();
	}

}

namespace demo
{
	void SceneUpdates::finishSceneBuild(rhi::CommandBuffer& cmd, bool appended)
	{
		if (appended)
		{
			advanceSceneTopologyVersion();
			recordSceneUpload(cmd);
		}
		m_scene.pending = false;
		m_scene.persistentDrawDataDirty = true;
		m_scene.dirtyPersistentDrawIndices.clear();
		++m_data.m_runtimeStats.sceneUploadCount;
		m_data.m_runtimeStats.pendingSceneUpdates = 0;
		m_data.m_runtimeStats.objectCount = m_scene.registry.getObjectCount();
		m_data.m_runtimeStats.meshletCount = m_geometryFeature.enableExperimentalMeshletPath
			? m_geometryFeature.meshletBuffer.getMeshletCount() : 0u;
		refreshSceneView();
	}
}
