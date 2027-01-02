#include "GPUSceneBuilder.h"
#ifdef MGIP_OPAQUE_INSTANCING
#include "OpaqueGroups.h"
#include "RasterVertex.h"
#endif
#ifdef MGIP_SPATIAL_BOUNDS
#include "RasterSpatialBounds.h"
#endif
#if defined(MGIP_CULL_INDEX_RANGES) || defined(MGIP_CUTOUT_RANGES)
#include "RasterIndexRanges.h"
#endif
#include "../../scene/geometry/GrassPatch.h"
#include "../../scene/geometry/MeshletConverter.h"
#include "SceneDrawIndex.h"
#include "SceneUploadMath.h"
#include "../features/Geometry/GeometryFeature.h"
#include "../diagnostics/RendererDiagnostics.h"
#include "../../loader/GltfLoader.h"
#include "SceneUploadPlan.h"
#include "../../core/ProfilerMarkers.h"
#include <cstdlib>
#include <cstring>
#include <unordered_map>

#include <bit>
static_assert(sizeof(demo::SceneMeshlet) == sizeof(shaderio::Meshlet));
static_assert(offsetof(demo::SceneMeshlet, boundsSphere) == offsetof(shaderio::Meshlet, boundsSphere));
static_assert(offsetof(demo::SceneMeshlet, coneAxisCutoff) == offsetof(shaderio::Meshlet, coneAxisCutoff));
static_assert(offsetof(demo::SceneMeshlet, vertexOffset) == offsetof(shaderio::Meshlet, vertexOffset));
static_assert(offsetof(demo::SceneMeshlet, indexOffset) == offsetof(shaderio::Meshlet, indexOffset));
static_assert(offsetof(demo::SceneMeshlet, indexCount) == offsetof(shaderio::Meshlet, indexCount));
static_assert(offsetof(demo::SceneMeshlet, materialIndex) == offsetof(shaderio::Meshlet, materialIndex));
static_assert(offsetof(demo::SceneMeshlet, objectIndex) == offsetof(shaderio::Meshlet, objectIndex));
static_assert(offsetof(demo::SceneMeshlet, flags) == offsetof(shaderio::Meshlet, flags));
static_assert(offsetof(demo::SceneMeshlet, localIndex) == offsetof(shaderio::Meshlet, localIndex));

namespace demo
{
	namespace
	{
#ifdef MGIP_TILE_DEFERRED
#ifdef MGIP_RASTER_LOD
		void setRasterLods(GPUSceneRegistrationDesc& desc, const SceneAsset& asset)
		{
			if (desc.materialIndex < asset.materials.size() &&
			    asset.materials[desc.materialIndex].name == grass::tuftMaterial)
			{
				desc.flags |= shaderio::LGPUCullFlagGrass;
				return;
			}
#ifdef MGIP_GPU_SKINNING
			// Rest-pose simplification error does not bound animated silhouettes.
			if (desc.flags & shaderio::LGPUCullFlagSkinned) return;
#endif
			if (desc.meshIndex >= asset.meshLodPayloads.size() || (desc.flags & shaderio::LGPUCullFlagTransparent))
				return;
			const bool cutout = (desc.flags & shaderio::LGPUCullFlagAlphaMask) != 0;
#ifdef MGIP_SPATIAL_BOUNDS
			if (!cutout && desc.indexCount >= raster_spatial::minIndices && desc.meshIndex < asset.meshes.size()
			    && desc.cullExtent != glm::vec3(0.f) && asset.meshletPayloads.empty())
			{
				const auto& mesh = asset.meshes[desc.meshIndex];
				const size_t bytes = size_t(mesh.vertexCount) * raster_vertex::sourceStride;
				if (!mesh.skinned && !mesh.dynamicShadowCaster && desc.indexCount == mesh.indexCount
				    && mesh.vertexOffset + bytes <= asset.vertexPayload.size())
					desc.spatialBounds = raster_spatial::build(
						{asset.vertexPayload.data() + mesh.vertexOffset, bytes}, desc.transform,
						glm::vec3(desc.boundsSphere), desc.cullExtent);
			}
#endif
			const auto& chain = asset.meshLodPayloads[desc.meshIndex];
			if (cutout && !chain.denseCutout) return;
			if (chain.occluderIndexCount > chain.indexData.size()) return;
			const size_t levelIndexCount = chain.indexData.size() - chain.occluderIndexCount;
#ifdef MGIP_TILE_DEPTH
			// Source triangles selected for the depth bootstrap follow the LODs.
			if (!cutout && chain.occluderIndexCount > 0)
			{
				desc.occluderOffset = static_cast<uint32_t>(levelIndexCount);
				desc.occluderCount = chain.occluderIndexCount;
			}
#endif
			const auto& m = desc.transform;
			const float scale = std::max({glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])),
			                              glm::length(glm::vec3(m[2]))});
			float error = 0;
			for (const auto& level : chain.levels)
			{
				if (desc.lodLevelCount == shaderio::LGPUCullDerivedLodCount ||
				    level.indexCount == 0 || uint64_t(level.indexOffset) + level.indexCount > levelIndexCount)
					break;
				// Simplification is incremental. Accumulate the per-level world error.
				error += scale * level.geometricError;
				desc.lodLevels[desc.lodLevelCount++] = {level.indexOffset, level.indexCount, error};
			}
#if defined(MGIP_CULL_INDEX_RANGES) || defined(MGIP_CUTOUT_RANGES)
#ifndef MGIP_CUTOUT_RANGES
			if (cutout) return;
#elif !defined(MGIP_CULL_INDEX_RANGES)
			if (!cutout) return;
#endif
			if (desc.indexCount < raster_range::minIndices || desc.meshIndex >= asset.meshes.size()
			    || desc.cullExtent == glm::vec3(0.f) || !asset.meshletPayloads.empty())
				return;
			const auto& mesh = asset.meshes[desc.meshIndex];
			const size_t vertexBytes = size_t(mesh.vertexCount) * raster_vertex::sourceStride;
			if (mesh.skinned || mesh.dynamicShadowCaster || mesh.indexCount != desc.indexCount
			    || mesh.indexOffset % sizeof(uint32_t) || !mesh.vertexCount
			    || mesh.vertexOffset + vertexBytes > asset.vertexPayload.size()
			    || mesh.indexOffset + uint64_t(mesh.indexCount) * sizeof(uint32_t) > asset.indexPayload.size())
				return;

			const std::span vertices(asset.vertexPayload.data() + mesh.vertexOffset, vertexBytes);
			const auto* base = reinterpret_cast<const uint32_t*>(asset.indexPayload.data() + mesh.indexOffset);
#ifdef MGIP_CUTOUT_RANGES
			if (cutout)
			{
				desc.cutoutBounds = raster_range::buildCutout(vertices, {base, mesh.indexCount}, desc.transform,
				                                              glm::vec3(desc.boundsSphere), desc.cullExtent);
				return;
			}
#endif
#ifdef MGIP_CULL_INDEX_RANGES
			const auto encode = [&](std::span<const uint32_t> indices) {
				return raster_range::build(vertices, indices, desc.transform, glm::vec3(desc.boundsSphere),
				                           desc.cullExtent);
			};
			desc.rangeBounds[0] = encode({base, mesh.indexCount});
			for (uint32_t i = 0; i < desc.lodLevelCount; ++i)
			{
				const auto& level = desc.lodLevels[i];
				desc.rangeBounds[i + 1] = encode({chain.indexData.data() + level.firstIndex, level.indexCount});
			}
#endif
#endif
		}
#endif
		void setCullExtent(GPUSceneRegistrationDesc& desc, const MeshRecord& mesh)
		{
			// A shared mesh may have several differently transformed draw instances.
			const auto half = (mesh.localBoundsMax - mesh.localBoundsMin) * 0.5f;
			if (!glm::all(glm::greaterThanEqual(half, glm::vec3(0))) || glm::dot(half, half) == 0.f)
				return;
			const auto center = glm::vec3(desc.transform * glm::vec4(mesh.localBoundsMin + half, 1.f));
			desc.cullExtent = glm::abs(center - glm::vec3(desc.boundsSphere))
				+ glm::abs(glm::vec3(desc.transform[0])) * half.x
				+ glm::abs(glm::vec3(desc.transform[1])) * half.y
				+ glm::abs(glm::vec3(desc.transform[2])) * half.z;
		}
#endif

		uint32_t buildDrawFlags(const MeshRecord& mesh)
		{
			uint32_t flags = shaderio::LGPUCullFlagFrustumCulling | shaderio::LGPUCullFlagOcclusionCulling;
			if (mesh.alphaMode == shaderio::LAlphaBlend)
			{
				flags = shaderio::LGPUCullFlagFrustumCulling | shaderio::LGPUCullFlagTransparent;
			}
			else if (mesh.alphaMode == shaderio::LAlphaMask)
			{
				flags |= shaderio::LGPUCullFlagAlphaMask;
			}
			return flags;
		}

		uint32_t buildMeshletDrawFlags(const MeshRecord& mesh)
		{
			uint32_t flags = shaderio::LGPUCullFlagFrustumCulling | shaderio::LGPUCullFlagOcclusionCulling;
			if (mesh.alphaMode == shaderio::LAlphaBlend)
			{
				flags = shaderio::LGPUCullFlagFrustumCulling | shaderio::LGPUCullFlagTransparent;
			}
			else if (mesh.alphaMode == shaderio::LAlphaMask)
			{
				flags |= shaderio::LGPUCullFlagAlphaMask;
			}
			return flags;
		}

	}
	bool GPUSceneBuilder::build(const GltfModel& model, const GltfUploadResult& uploadResult)
	{
		VKDEMO_CPU_SCOPE("Renderer.RebuildGltfScene");

		bool appendedObjects = false;
		bool appendedMeshlets = false;

		for (size_t meshIndex = 0; meshIndex < uploadResult.meshes.size() && meshIndex < model.meshes.size(); ++
		     meshIndex)
		{
			const MeshHandle meshHandle = uploadResult.meshes[meshIndex];
			const uint64_t meshKey = packMeshHandleKey(meshHandle);
			if (m_drawIndex.objectHandleByMeshHandle.find(meshKey) != m_drawIndex.objectHandleByMeshHandle.end())
			{
				continue;
			}

			const MeshRecord* meshRecord = m_geometryFeature.sceneMeshPool.tryGet(meshHandle);
			if (meshRecord == nullptr)
			{
				continue;
			}

			GPUSceneRegistrationDesc desc{};
			desc.meshHandle = meshHandle;
			desc.meshIndex = static_cast<uint32_t>(meshIndex);
			desc.materialIndex = meshRecord->materialIndex >= 0
				                     ? static_cast<uint32_t>(meshRecord->materialIndex)
				                     : UINT32_MAX;
			desc.transform = meshRecord->transform;
			desc.boundsSphere = glm::vec4(meshRecord->worldBoundsCenter, meshRecord->worldBoundsRadius);
			desc.flags = buildDrawFlags(*meshRecord);
			desc.indexCount = meshRecord->indexCount;
			desc.firstIndex = meshRecord->firstIndex;
			desc.vertexOffset = meshRecord->vertexOffset;

			const uint32_t objectDrawIndex = m_sceneRegistry.getObjectCount();
#ifdef MGIP_TILE_DEFERRED
			setCullExtent(desc, *meshRecord);
#endif
			const GPUSceneObjectHandle objectHandle = m_sceneRegistry.registerObject(desc);
			m_drawIndex.objectHandleByMeshHandle[meshKey] = objectHandle;
			appendedObjects = true;

			if (m_geometryFeature.enableExperimentalMeshletPath)
			{
				MeshletConversionResult meshlets = MeshletConverter::convert(model.meshes[meshIndex]);
				const uint32_t baseMeshletIndex = static_cast<uint32_t>(m_geometryFeature.meshletDataCpu.size());
				const uint32_t baseIndexOffset = static_cast<uint32_t>(m_geometryFeature.meshletIndicesCpu.size());
				const uint32_t flags = buildMeshletDrawFlags(*meshRecord);
				for (uint32_t localMeshletIndex = 0; localMeshletIndex < static_cast<uint32_t>(meshlets.meshlets.size())
				     ;
				     ++localMeshletIndex)
				{
					auto& meshlet = meshlets.meshlets[localMeshletIndex];
					meshlet.materialIndex = desc.materialIndex;
					meshlet.objectIndex = objectDrawIndex;
					meshlet.flags = flags;
					meshlet.localIndex = localMeshletIndex;
					meshlet.indexOffset += baseIndexOffset;
				}
				if (!meshlets.meshlets.empty())
				{
					m_drawIndex.drawIndexByMeshHandle.emplace(meshKey, baseMeshletIndex);
					for (const auto& record : meshlets.meshlets)
						m_geometryFeature.meshletDataCpu.push_back(std::bit_cast<shaderio::Meshlet>(record));
					appendedMeshlets = true;
					if (m_drawIndex.meshHandleByDrawIndex.size() < m_geometryFeature.meshletDataCpu.size())
					{
						m_drawIndex.meshHandleByDrawIndex.resize(m_geometryFeature.meshletDataCpu.size(), kNullMeshHandle);
					}
					for (uint32_t localMeshletIndex = 0; localMeshletIndex < static_cast<uint32_t>(meshlets.meshlets.
						     size());
					     ++localMeshletIndex)
					{
						const auto& meshlet = meshlets.meshlets[localMeshletIndex];
						const uint32_t drawIndex = baseMeshletIndex + localMeshletIndex;
						m_drawIndex.meshHandleByDrawIndex[drawIndex] = meshHandle;
						m_drawIndex.bindPersistentDrawIdentity(drawIndex, UINT32_MAX, objectHandle, objectDrawIndex);
						if (meshRecord->alphaMode == shaderio::LAlphaBlend)
						{
							m_drawIndex.transparentDrawIndices.push_back(drawIndex);
						}
						else if (meshRecord->alphaMode == shaderio::LAlphaMask)
						{
							m_drawIndex.alphaTestDrawIndices.push_back(drawIndex);
						}
						else
						{
							m_drawIndex.opaqueDrawIndices.push_back(drawIndex);
						}

						if (std::getenv("MGIP_MESHLET_TRACE") != nullptr
						    && m_geometryFeature.meshletCullObjectsCpu.size() < 4u)
						{
							LOGI("[MeshletTrace] draw=%u indexCount=%u firstIndex=%u vertexOffset=%d "
							     "sphere=(%.2f,%.2f,%.2f) r=%.2f alphaMode=%d",
							     drawIndex, meshlet.indexCount, meshlet.indexOffset, meshRecord->vertexOffset,
							     meshlet.boundsSphere.x, meshlet.boundsSphere.y, meshlet.boundsSphere.z,
							     meshlet.boundsSphere.w, meshRecord->alphaMode);
						}
						m_geometryFeature.meshletCullObjectsCpu.push_back(shaderio::GPUCullObject{
							.sphereCenterRadius = transformBoundsSphere(meshRecord->transform, meshlet.boundsSphere),
							.indexCount = meshlet.indexCount,
							.firstIndex = meshlet.indexOffset,
							.vertexOffset = meshRecord->vertexOffset,
							.flags = flags,
						});
					}
				}
				if (!meshlets.packedIndices.empty())
				{
					m_geometryFeature.meshletIndicesCpu.insert(m_geometryFeature.meshletIndicesCpu.end(), meshlets.packedIndices.begin(),
					                           meshlets.packedIndices.end());
				}
				m_runtimeStats.meshletTriangleCount += meshlets.triangleCount;
				if (!meshlets.meshlets.empty())
				{
					continue;
				}
			}

			m_drawIndex.drawIndexByMeshHandle[meshKey] = objectDrawIndex;
			if (objectDrawIndex >= m_drawIndex.meshHandleByDrawIndex.size())
			{
				m_drawIndex.meshHandleByDrawIndex.resize(objectDrawIndex + 1u, kNullMeshHandle);
			}
			m_drawIndex.meshHandleByDrawIndex[objectDrawIndex] = meshHandle;
			m_drawIndex.bindPersistentDrawIdentity(objectDrawIndex, UINT32_MAX, objectHandle, objectDrawIndex);
			if (meshRecord->alphaMode == shaderio::LAlphaBlend)
			{
				m_drawIndex.transparentDrawIndices.push_back(objectDrawIndex);
			}
			else if (meshRecord->alphaMode == shaderio::LAlphaMask)
			{
				m_drawIndex.alphaTestDrawIndices.push_back(objectDrawIndex);
			}
			else
			{
				m_drawIndex.opaqueDrawIndices.push_back(objectDrawIndex);
			}
		}

		if (m_geometryFeature.enableExperimentalMeshletPath && appendedMeshlets)
		{
			m_geometryFeature.meshletUploadDirty = true;
		}
		return appendedObjects;
	}

	bool GPUSceneBuilder::build(const SceneAsset& asset,
	                                              const SceneUploadPlan& plan,
	                                              const SceneUploadResult& uploadResult)
	{
		VKDEMO_CPU_SCOPE("Renderer.RebuildAssetScene");
#ifdef MGIP_OPAQUE_INSTANCING
		raster_vertex::OpaqueGroups groups;
		const auto classify = [&](GPUSceneRegistrationDesc& desc)
		{
			const auto id = desc.meshIndex;
			if (!asset.meshletPayloads.empty() || id >= asset.meshes.size() || id >= asset.meshLodPayloads.size()
			    || desc.materialIndex >= asset.materials.size() || desc.vertexOffset < 0
			    || (desc.flags & (shaderio::LGPUCullFlagGrass | shaderio::LGPUCullFlagTransparent |
			                      shaderio::LGPUCullFlagAlphaMask)) != 0)
				return;
			const auto& mesh = asset.meshes[id];
			const size_t vb = size_t(mesh.vertexCount) * raster_vertex::sourceStride;
			const size_t ib = size_t(mesh.indexCount) * sizeof(uint32_t);
			if (!vb || !ib || mesh.skinned || mesh.dynamicShadowCaster || mesh.indexCount != desc.indexCount
			    || mesh.vertexOffset + vb > asset.vertexPayload.size() || mesh.indexOffset + ib > asset.indexPayload.size())
				return;
			desc.opaqueGroup = groups.find(desc.materialIndex, {asset.vertexDataPtr() + mesh.vertexOffset, vb},
			                               std::as_bytes(std::span(asset.indexDataPtr() + mesh.indexOffset, ib)),
			                               asset.meshLodPayloads[id].indexData);
		};
#endif

		bool appendedObjects = false;
		bool appendedMeshlets = false;

		std::vector<SceneDrawBucket> primaryBucketByMeshIndex(asset.meshes.size(), SceneDrawBucket::Opaque);
		std::vector<bool> hasPrimaryBucketByMeshIndex(asset.meshes.size(), false);
		std::vector<glm::vec4> primaryBoundsSphereByMeshIndex(asset.meshes.size(), glm::vec4(0.0f));
		std::vector<bool> hasPrimaryBoundsSphereByMeshIndex(asset.meshes.size(), false);

		for (const DrawCommandBuildPlan& draw : plan.drawCommands)
		{
			if (draw.meshIndex < primaryBucketByMeshIndex.size() && !hasPrimaryBucketByMeshIndex[draw.meshIndex])
			{
				primaryBucketByMeshIndex[draw.meshIndex] = draw.bucket;
				hasPrimaryBucketByMeshIndex[draw.meshIndex] = true;
			}
		}
		for (const InstanceCullRecord& cullRecord : plan.cullRecords)
		{
			if (cullRecord.meshIndex < primaryBoundsSphereByMeshIndex.size() && !hasPrimaryBoundsSphereByMeshIndex[
				cullRecord.meshIndex])
			{
				primaryBoundsSphereByMeshIndex[cullRecord.meshIndex] = cullRecord.boundingSphere;
				hasPrimaryBoundsSphereByMeshIndex[cullRecord.meshIndex] = true;
			}
		}

		bool hasCompleteInstanceMeshletPayload =
			m_geometryFeature.enableExperimentalMeshletPath && !uploadResult.drawRecords.empty();
		for (const SceneUploadResult::SceneDrawRecord& drawRecord : uploadResult.drawRecords)
		{
			if (!hasCompleteInstanceMeshletPayload)
			{
				break;
			}
			if (drawRecord.meshIndex >= uploadResult.meshes.size()
				|| drawRecord.meshIndex >= asset.meshes.size()
				|| drawRecord.meshIndex >= asset.meshletPayloads.size())
			{
				hasCompleteInstanceMeshletPayload = false;
				break;
			}
			const SceneAsset::MeshletPayload& payload = asset.meshletPayloads[drawRecord.meshIndex];
			hasCompleteInstanceMeshletPayload =
				!payload.meshletData.empty()
				&& payload.meshletData.size() % sizeof(shaderio::Meshlet) == 0u;
		}

		if (!hasCompleteInstanceMeshletPayload && !uploadResult.drawRecords.empty())
		{
			for (uint32_t drawRecordIndex = 0; drawRecordIndex < static_cast<uint32_t>(uploadResult.drawRecords.size());
			     ++drawRecordIndex)
			{
				const SceneUploadResult::SceneDrawRecord& drawRecord = uploadResult.drawRecords[drawRecordIndex];
				if (drawRecord.meshIndex >= uploadResult.meshes.size() || drawRecord.meshIndex >= asset.meshes.size())
				{
					continue;
				}

				const MeshHandle meshHandle = drawRecord.meshHandle;
				const uint64_t meshKey = packMeshHandleKey(meshHandle);
				const MeshRecord* meshRecord = m_geometryFeature.sceneMeshPool.tryGet(meshHandle);
				if (meshRecord == nullptr)
				{
					continue;
				}

				GPUSceneRegistrationDesc desc{};
				desc.meshHandle = meshHandle;
				desc.meshIndex = drawRecord.meshIndex;
				desc.materialIndex = drawRecord.materialIndex;
				desc.transform = drawRecord.worldTransform;
				desc.boundsSphere = glm::vec4(meshRecord->worldBoundsCenter, meshRecord->worldBoundsRadius);
				desc.flags = buildDrawFlags(*meshRecord);
				desc.indexCount = meshRecord->indexCount;
				desc.firstIndex = meshRecord->firstIndex;
				desc.vertexOffset = meshRecord->vertexOffset;
				if (drawRecord.boundsSphere.w > 0.0f)
				{
					desc.boundsSphere = drawRecord.boundsSphere;
				}

				const uint32_t objectDrawIndex = m_sceneRegistry.getObjectCount();
#ifdef MGIP_TILE_DEFERRED
				setCullExtent(desc, *meshRecord);
#ifdef MGIP_GPU_SKINNING
				if (asset.meshes[desc.meshIndex].skinned) desc.flags |= shaderio::LGPUCullFlagSkinned;
#endif
#ifdef MGIP_RASTER_LOD
				setRasterLods(desc, asset);
#ifdef MGIP_OPAQUE_INSTANCING
				classify(desc);
#endif
#endif
#endif
				const GPUSceneObjectHandle objectHandle = m_sceneRegistry.registerObject(desc);
				if (m_drawIndex.objectHandleByMeshHandle.find(meshKey) == m_drawIndex.objectHandleByMeshHandle.end())
				{
					m_drawIndex.objectHandleByMeshHandle[meshKey] = objectHandle;
				}
				if (drawRecordIndex < m_drawIndex.objectHandleByDrawRecord.size())
				{
					m_drawIndex.objectHandleByDrawRecord[drawRecordIndex] = objectHandle;
				}
				if (drawRecordIndex < m_drawIndex.drawIndexByDrawRecord.size())
				{
					m_drawIndex.drawIndexByDrawRecord[drawRecordIndex] = objectDrawIndex;
				}
				m_drawIndex.objectHandlesByMeshHandle[meshKey].push_back(objectHandle);

				SceneDrawBucket bucket = SceneDrawBucket::Opaque;
				if (drawRecord.alphaMode == shaderio::LAlphaBlend)
				{
					bucket = SceneDrawBucket::Transparent;
				}
				else if (drawRecord.alphaMode == shaderio::LAlphaMask)
				{
					bucket = SceneDrawBucket::AlphaMask;
				}
				m_drawIndex.append(meshKey, meshHandle, objectDrawIndex, bucket);
				m_drawIndex.bindPersistentDrawIdentity(objectDrawIndex, drawRecordIndex, objectHandle, objectDrawIndex);
				appendedObjects = true;
			}

			return appendedObjects;
		}

		if (hasCompleteInstanceMeshletPayload)
		{
			std::vector<uint32_t> packedIndexBaseByMesh(asset.meshletPayloads.size(), UINT32_MAX);
			for (uint32_t drawRecordIndex = 0;
			     drawRecordIndex < static_cast<uint32_t>(uploadResult.drawRecords.size());
			     ++drawRecordIndex)
			{
				const SceneUploadResult::SceneDrawRecord& drawRecord = uploadResult.drawRecords[drawRecordIndex];
				if (drawRecord.meshIndex >= uploadResult.meshes.size()
					|| drawRecord.meshIndex >= asset.meshes.size()
					|| drawRecord.meshIndex >= asset.meshletPayloads.size())
				{
					continue;
				}

				const MeshHandle meshHandle = drawRecord.meshHandle;
				const MeshRecord* meshRecord = m_geometryFeature.sceneMeshPool.tryGet(meshHandle);
				if (meshRecord == nullptr)
				{
					continue;
				}
				const uint64_t meshKey = packMeshHandleKey(meshHandle);
				const SceneAsset::MeshletPayload& meshletPayload = asset.meshletPayloads[drawRecord.meshIndex];
				const uint32_t meshletCount = static_cast<uint32_t>(
					meshletPayload.meshletData.size() / sizeof(shaderio::Meshlet));
				const shaderio::Meshlet* sourceMeshlets =
					reinterpret_cast<const shaderio::Meshlet*>(meshletPayload.meshletData.data());
				const uint32_t* sourcePackedIndices =
					reinterpret_cast<const uint32_t*>(meshletPayload.indexData.data());
				const uint32_t packedIndexCount = static_cast<uint32_t>(
					meshletPayload.indexData.size() / sizeof(uint32_t));

				uint32_t flags = shaderio::LGPUCullFlagFrustumCulling | shaderio::LGPUCullFlagOcclusionCulling;
				SceneDrawBucket bucket = SceneDrawBucket::Opaque;
				if (drawRecord.alphaMode == shaderio::LAlphaBlend)
				{
					flags = shaderio::LGPUCullFlagFrustumCulling | shaderio::LGPUCullFlagTransparent;
					bucket = SceneDrawBucket::Transparent;
				}
				else if (drawRecord.alphaMode == shaderio::LAlphaMask)
				{
					flags |= shaderio::LGPUCullFlagAlphaMask;
					bucket = SceneDrawBucket::AlphaMask;
				}

				GPUSceneRegistrationDesc desc{};
				desc.meshHandle = meshHandle;
				desc.meshIndex = drawRecord.meshIndex;
				desc.materialIndex = drawRecord.materialIndex;
				desc.transform = drawRecord.worldTransform;
				desc.boundsSphere = drawRecord.boundsSphere.w > 0.0f
					                    ? drawRecord.boundsSphere
					                    : computeTransformedBoundsSphere(*meshRecord, drawRecord.worldTransform);
				desc.flags = flags;
				desc.indexCount = meshRecord->indexCount;
				desc.firstIndex = meshRecord->firstIndex;
				desc.vertexOffset = meshRecord->vertexOffset;

				const uint32_t sceneObjectIndex = m_sceneRegistry.getObjectCount();
#ifdef MGIP_TILE_DEFERRED
				setCullExtent(desc, *meshRecord);
#ifdef MGIP_GPU_SKINNING
				if (asset.meshes[desc.meshIndex].skinned) desc.flags |= shaderio::LGPUCullFlagSkinned;
#endif
#ifdef MGIP_RASTER_LOD
				setRasterLods(desc, asset);
#ifdef MGIP_OPAQUE_INSTANCING
				classify(desc);
#endif
#endif
#endif
				const GPUSceneObjectHandle objectHandle = m_sceneRegistry.registerObject(desc);
				m_drawIndex.objectHandleByMeshHandle.emplace(meshKey, objectHandle);
				m_drawIndex.objectHandlesByMeshHandle[meshKey].push_back(objectHandle);
				m_drawIndex.objectHandleByDrawRecord[drawRecordIndex] = objectHandle;
				appendedObjects = true;

				uint32_t& packedIndexBase = packedIndexBaseByMesh[drawRecord.meshIndex];
				if (packedIndexBase == UINT32_MAX)
				{
					packedIndexBase = static_cast<uint32_t>(m_geometryFeature.meshletIndicesCpu.size());
					if (sourcePackedIndices != nullptr && packedIndexCount > 0u)
					{
						m_geometryFeature.meshletIndicesCpu.insert(
							m_geometryFeature.meshletIndicesCpu.end(), sourcePackedIndices, sourcePackedIndices + packedIndexCount);
					}
					m_runtimeStats.meshletTriangleCount += packedIndexCount / 3u;
				}

				const uint32_t baseMeshletDrawIndex = static_cast<uint32_t>(m_geometryFeature.meshletDataCpu.size());
				m_drawIndex.drawIndexByMeshHandle.emplace(meshKey, baseMeshletDrawIndex);
				if (m_drawIndex.meshHandleByDrawIndex.size() < baseMeshletDrawIndex + meshletCount)
				{
					m_drawIndex.meshHandleByDrawIndex.resize(baseMeshletDrawIndex + meshletCount, kNullMeshHandle);
				}
				for (uint32_t localMeshletIndex = 0; localMeshletIndex < meshletCount; ++localMeshletIndex)
				{
					shaderio::Meshlet meshlet = sourceMeshlets[localMeshletIndex];
					meshlet.materialIndex = drawRecord.materialIndex;
					meshlet.objectIndex = sceneObjectIndex;
					meshlet.flags = flags;
					meshlet.localIndex = localMeshletIndex;
					meshlet.indexOffset += packedIndexBase;

					const uint32_t drawIndex = static_cast<uint32_t>(m_geometryFeature.meshletDataCpu.size());
					m_geometryFeature.meshletDataCpu.push_back(meshlet);
					m_drawIndex.meshHandleByDrawIndex[drawIndex] = meshHandle;
					m_drawIndex.bindPersistentDrawIdentity(drawIndex, drawRecordIndex, objectHandle, sceneObjectIndex);
					switch (bucket)
					{
					case SceneDrawBucket::Transparent:
						m_drawIndex.transparentDrawIndices.push_back(drawIndex);
						break;
					case SceneDrawBucket::AlphaMask:
						m_drawIndex.alphaTestDrawIndices.push_back(drawIndex);
						break;
					case SceneDrawBucket::Opaque:
					default:
						m_drawIndex.opaqueDrawIndices.push_back(drawIndex);
						break;
					}
					m_geometryFeature.meshletCullObjectsCpu.push_back(shaderio::GPUCullObject{
						.sphereCenterRadius = transformBoundsSphere(drawRecord.worldTransform, meshlet.boundsSphere),
						.indexCount = meshlet.indexCount,
						.firstIndex = meshlet.indexOffset,
						.vertexOffset = meshRecord->vertexOffset,
						.flags = flags,
					});
				}
				appendedMeshlets = appendedMeshlets || meshletCount > 0u;
			}

			if (appendedMeshlets)
			{
				m_geometryFeature.meshletUploadDirty = true;
			}
			return appendedObjects;
		}

		for (size_t meshIndex = 0; meshIndex < uploadResult.meshes.size() && meshIndex < asset.meshes.size(); ++
		     meshIndex)
		{
			const MeshHandle meshHandle = uploadResult.meshes[meshIndex];
			const uint64_t meshKey = packMeshHandleKey(meshHandle);
			if (m_drawIndex.objectHandleByMeshHandle.find(meshKey) != m_drawIndex.objectHandleByMeshHandle.end())
			{
				continue;
			}

			const MeshRecord* meshRecord = m_geometryFeature.sceneMeshPool.tryGet(meshHandle);
			if (meshRecord == nullptr)
			{
				continue;
			}

			GPUSceneRegistrationDesc desc{};
			desc.meshHandle = meshHandle;
			desc.meshIndex = static_cast<uint32_t>(meshIndex);
			desc.materialIndex = meshRecord->materialIndex >= 0
				                     ? static_cast<uint32_t>(meshRecord->materialIndex)
				                     : UINT32_MAX;
			desc.transform = meshRecord->transform;
			desc.boundsSphere = glm::vec4(meshRecord->worldBoundsCenter, meshRecord->worldBoundsRadius);
			desc.flags = buildDrawFlags(*meshRecord);
			desc.indexCount = meshRecord->indexCount;
			desc.firstIndex = meshRecord->firstIndex;
			desc.vertexOffset = meshRecord->vertexOffset;

			const uint32_t objectDrawIndex = m_sceneRegistry.getObjectCount();
			SceneDrawBucket bucket = SceneDrawBucket::Opaque;
			if (meshIndex < primaryBucketByMeshIndex.size() && hasPrimaryBucketByMeshIndex[meshIndex])
			{
				bucket = primaryBucketByMeshIndex[meshIndex];
			}

			if (meshIndex < primaryBoundsSphereByMeshIndex.size() && hasPrimaryBoundsSphereByMeshIndex[meshIndex])
			{
				desc.boundsSphere = primaryBoundsSphereByMeshIndex[meshIndex];
			}

#ifdef MGIP_TILE_DEFERRED
			setCullExtent(desc, *meshRecord);
#ifdef MGIP_GPU_SKINNING
			if (asset.meshes[desc.meshIndex].skinned) desc.flags |= shaderio::LGPUCullFlagSkinned;
#endif
#ifdef MGIP_RASTER_LOD
			setRasterLods(desc, asset);
#ifdef MGIP_OPAQUE_INSTANCING
			classify(desc);
#endif
#endif
#endif
			const GPUSceneObjectHandle objectHandle = m_sceneRegistry.registerObject(desc);
			m_drawIndex.objectHandleByMeshHandle[meshKey] = objectHandle;
			appendedObjects = true;

			if (m_geometryFeature.enableExperimentalMeshletPath && meshIndex < asset.meshletPayloads.size())
			{
				const SceneAsset::MeshletPayload& meshletPayload = asset.meshletPayloads[meshIndex];
				const size_t meshletStride = sizeof(shaderio::Meshlet);
				const uint32_t meshletCount =
					meshletStride > 0 ? static_cast<uint32_t>(meshletPayload.meshletData.size() / meshletStride) : 0u;
				if (meshletCount > 0)
				{
					const uint32_t baseMeshletIndex = static_cast<uint32_t>(m_geometryFeature.meshletDataCpu.size());
					const uint32_t baseIndexOffset = static_cast<uint32_t>(m_geometryFeature.meshletIndicesCpu.size());
					const uint32_t flags = buildMeshletDrawFlags(*meshRecord);
					const shaderio::Meshlet* sourceMeshlets =
						reinterpret_cast<const shaderio::Meshlet*>(meshletPayload.meshletData.data());
					const uint32_t* sourcePackedIndices =
						reinterpret_cast<const uint32_t*>(meshletPayload.indexData.data());
					const uint32_t packedIndexCount = static_cast<uint32_t>(meshletPayload.indexData.size() / sizeof(
						uint32_t));

					m_drawIndex.drawIndexByMeshHandle.emplace(meshKey, baseMeshletIndex);
					if (m_drawIndex.meshHandleByDrawIndex.size() < baseMeshletIndex + meshletCount)
					{
						m_drawIndex.meshHandleByDrawIndex.resize(baseMeshletIndex + meshletCount, kNullMeshHandle);
					}
					appendedMeshlets = true;

					for (uint32_t localMeshletIndex = 0; localMeshletIndex < meshletCount; ++localMeshletIndex)
					{
						shaderio::Meshlet meshlet = sourceMeshlets[localMeshletIndex];
						meshlet.materialIndex = desc.materialIndex;
						meshlet.objectIndex = objectDrawIndex;
						meshlet.flags = flags;
						meshlet.localIndex = localMeshletIndex;
						meshlet.indexOffset += baseIndexOffset;

						const uint32_t drawIndex = baseMeshletIndex + localMeshletIndex;
						m_geometryFeature.meshletDataCpu.push_back(meshlet);
						m_drawIndex.meshHandleByDrawIndex[drawIndex] = meshHandle;
						m_drawIndex.bindPersistentDrawIdentity(drawIndex, UINT32_MAX, objectHandle, objectDrawIndex);

						switch (bucket)
						{
						case SceneDrawBucket::Transparent:
							m_drawIndex.transparentDrawIndices.push_back(drawIndex);
							break;
						case SceneDrawBucket::AlphaMask:
							m_drawIndex.alphaTestDrawIndices.push_back(drawIndex);
							break;
						case SceneDrawBucket::Opaque:
						default:
							m_drawIndex.opaqueDrawIndices.push_back(drawIndex);
							break;
						}

						m_geometryFeature.meshletCullObjectsCpu.push_back(shaderio::GPUCullObject{
							.sphereCenterRadius = transformBoundsSphere(meshRecord->transform, meshlet.boundsSphere),
							.indexCount = meshlet.indexCount,
							.firstIndex = meshlet.indexOffset,
							.vertexOffset = meshRecord->vertexOffset,
							.flags = flags,
						});
					}

					if (sourcePackedIndices != nullptr && packedIndexCount > 0)
					{
						m_geometryFeature.meshletIndicesCpu.insert(m_geometryFeature.meshletIndicesCpu.end(),
						                           sourcePackedIndices,
						                           sourcePackedIndices + packedIndexCount);
					}
					m_runtimeStats.meshletTriangleCount += packedIndexCount / 3u;
					continue;
				}
			}

			m_drawIndex.append(meshKey, meshHandle, objectDrawIndex, bucket);
			m_drawIndex.bindPersistentDrawIdentity(objectDrawIndex, UINT32_MAX, objectHandle, objectDrawIndex);
		}

		if (m_geometryFeature.enableExperimentalMeshletPath && appendedMeshlets)
		{
			m_geometryFeature.meshletUploadDirty = true;
		}
		return appendedObjects;
	}

}
