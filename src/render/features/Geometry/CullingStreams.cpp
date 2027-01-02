#include "../../frame/FrameSubmission.h"
#include "../../diagnostics/OpaqueProbe.h"
#if defined(MGIP_OPAQUE_MATERIAL_ORDER) && defined(MGIP_FRAME_TRACE)
#include "../../../core/FrameTrace.h"
#endif
#include "../../gpu_scene/SceneAssetResources.h"
#include <utility>

#include <cstdlib>
#include "../../../rhi/RHIFactory.h"
#include "../../view/ClipSpaceConvention.h"
#include "../../resources/BatchUploadContext.h"
#include "../../../core/ProfilerMarkers.h"
// PNG writer for --dump-frame. tinygltf already compiles STB_IMAGE_WRITE_IMPLEMENTATION into
// its translation unit, so only the declarations are included here; defining the implementation
// again would collide at link time (LNK2005 on stbi_write_*).
#include "stb_image_write.h"


#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <limits>
#include <numeric>
#include <random>
#include <type_traits>
#include <unordered_map>

#include "../../frame/FrameBufferWrites.h"
#ifdef MGIP_PACK_GBUFFER_DRAWS
#include "GBufferDraw.h"
#endif
namespace demo
{
using namespace frame_detail;
	namespace
	{
#ifdef MGIP_OPAQUE_PROBE
		// The depth bootstrap always uses the original count, even during split sweeps.
		constexpr size_t drawCountBytes = 2 * sizeof(shaderio::GPUCullDrawCounts);
#else
		constexpr size_t drawCountBytes = sizeof(shaderio::GPUCullDrawCounts);
#endif
#ifdef MGIP_PACK_GBUFFER_DRAWS
		using GBufferRecord = shaderio::GBufferDraw;
#else
		using GBufferRecord = shaderio::DrawUniforms;
#endif

		[[nodiscard]] glm::vec4 normalizePlane(glm::vec4 plane)
		{
			const float length = glm::length(glm::vec3(plane));
			return length > 0.0f ? plane / length : plane;
		}

		[[nodiscard]] std::array<glm::vec4, shaderio::LGPUCullingFrustumPlaneCount> extractFrustumPlanes(
			const glm::mat4& viewProjection)
		{
			const glm::mat4 transposed = glm::transpose(viewProjection);
			return {
				normalizePlane(transposed[3] + transposed[0]),
				normalizePlane(transposed[3] - transposed[0]),
				normalizePlane(transposed[3] + transposed[1]),
				normalizePlane(transposed[3] - transposed[1]),
				normalizePlane(transposed[3] + transposed[2]),
				normalizePlane(transposed[3] - transposed[2]),
			};
		}

	} // namespace
	void CullingStreams::updateGPUCullingDepthPyramidArgumentTable(uint32_t frameIndex,
	                                                             const rhi::TextureViewHandle* mipViews,
	                                                             uint32_t mipCount)
	{
		if (frameIndex >= m_state.m_device.gpuCullingArgumentTables.size()
			|| m_state.m_device.gpuCullingArgumentTables[frameIndex].isNull()
			|| mipViews == nullptr || mipCount == 0)
		{
			return;
		}

		// A301: the binding layout of the culling bind group belongs to the visibility module.
		writeCullingDepthPyramidBinding(m_runtime.device(), m_state.m_device.gpuCullingArgumentTables[frameIndex],
		                                mipViews, mipCount);
	}
	uint32_t CullingStreams::getGPUCullingIndirectCommandStride() const
	{
		static_assert(sizeof(shaderio::GPUCullIndirectCommand) == 20);
		static_assert(offsetof(shaderio::GPUCullIndirectCommand, firstInstance) == 16);
		const auto& indirect = m_state.m_indirectExecution;
		if (!indirect.supports(1, true))
			throw std::runtime_error("GPU culling requires counted indexed indirect execution");
		return indirect.stride();
	}

	uint32_t CullingStreams::getShadowCullingMeshCapacity(uint32_t frameIndex) const
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size())
		{
			return 0;
		}
		return m_frames.m_perFrame.frameUserData[frameIndex].shadowCullingMeshCapacity;
	}

	void CullingStreams::ensureGPUCullingBuffers(PerFrameResources::FrameUserData& frameUserData,
	                                           uint32_t requiredMeshCount)
	{
		const uint32_t requiredCapacity = std::max(requiredMeshCount, 1u);
		if (frameUserData.gpuCullingMeshCapacity >= requiredCapacity)
		{
			return;
		}

		++m_frames.m_visibilityResources.diagnostics.ringAllocations;
		if (!frameUserData.gpuCullingObjectBuffer.isNull() || !frameUserData.visibility.indirectBuffer.isNull()
			|| !frameUserData.visibility.drawCountBuffer.isNull()
			|| !frameUserData.visibility.statsBuffer.isNull() || !frameUserData.visibility.resultBuffer.isNull()
			|| !frameUserData.visibility.statsStaging.isNull() || !frameUserData.visibility.drawCountStaging.isNull()
			|| !frameUserData.visibility.resultStaging.isNull())
		{
			// These per-frame buffers are consumed by submitted graphics work and some
			// passes read the previous frame's culling outputs. When scene switches force
			// a capacity jump, retire the whole frame ring before destroying buffers.
			m_state.waitForAllFrameSlots();
		}
		if (!frameUserData.gpuCullingObjectBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.gpuCullingObjectBuffer);
		if (!frameUserData.visibility.indirectBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.visibility.indirectBuffer);
		if (!frameUserData.visibility.drawCountBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.visibility.drawCountBuffer);
		if (!frameUserData.visibility.statsBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.visibility.statsBuffer);
		if (!frameUserData.visibility.resultBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.visibility.resultBuffer);
		if (!frameUserData.visibility.statsStaging.isNull()) m_runtime.device().destroyBuffer(frameUserData.visibility.statsStaging);
		if (!frameUserData.visibility.drawCountStaging.isNull()) m_runtime.device().destroyBuffer(frameUserData.visibility.drawCountStaging);
		if (!frameUserData.visibility.resultStaging.isNull()) m_runtime.device().destroyBuffer(frameUserData.visibility.resultStaging);

		frameUserData.gpuCullingObjectBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = sizeof(shaderio::GPUCullObject) * requiredCapacity,
			.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::shaderDeviceAddress,
			.memoryUsage = rhi::MemoryUsage::cpuToGpu,
			.allowGpuAddress = true,
			.debugName = "gpuCullingObjectBuffer",
		});
		frameUserData.visibility.indirectBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
#if defined(MGIP_OPAQUE_INSTANCING)
			// The sixth segment maps secondary instances to the original per-object transforms.
			.size = static_cast<uint64_t>(getGPUCullingIndirectCommandStride()) * requiredCapacity * 6u,
#elif defined(MGIP_TILE_DEPTH)
			// Segment four is the depth-only subset, indexed by the opaque compact slot.
			.size = static_cast<uint64_t>(getGPUCullingIndirectCommandStride()) * requiredCapacity * 5u,
#else
			.size = static_cast<uint64_t>(getGPUCullingIndirectCommandStride()) * requiredCapacity * 4u,
#endif
			.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::indirect
			       | rhi::BufferUsageFlags::transferDst
			       | rhi::BufferUsageFlags::shaderDeviceAddress,
			.memoryUsage = rhi::MemoryUsage::gpuOnly,
			.allowGpuAddress = true,
			.debugName = "gpuCullingIndirectBuffer",
		});
		frameUserData.visibility.drawCountBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = drawCountBytes,
			.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::indirect
			       | rhi::BufferUsageFlags::transferDst | rhi::BufferUsageFlags::transferSrc
			       | rhi::BufferUsageFlags::shaderDeviceAddress,
			.memoryUsage = rhi::MemoryUsage::gpuOnly,
			.allowGpuAddress = true,
			.debugName = "gpuCullingDrawCountBuffer",
		});
		frameUserData.visibility.statsBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = sizeof(shaderio::GPUCullStats),
			.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::transferDst
			       | rhi::BufferUsageFlags::transferSrc | rhi::BufferUsageFlags::shaderDeviceAddress,
			.memoryUsage = rhi::MemoryUsage::gpuOnly,
			.allowGpuAddress = true,
			.debugName = "gpuCullingStatsBuffer",
		});
		frameUserData.visibility.resultBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = sizeof(uint32_t) * requiredCapacity,
			.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::transferSrc
			       | rhi::BufferUsageFlags::shaderDeviceAddress,
			.memoryUsage = rhi::MemoryUsage::gpuOnly,
			.allowGpuAddress = true,
			.debugName = "gpuCullingResultBuffer",
		});
		// gpuToCpu staging: CullingPass copies the device-local outputs here after culling.
		frameUserData.visibility.statsStaging = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = sizeof(shaderio::GPUCullStats),
			.usage = rhi::BufferUsageFlags::transferDst,
			.memoryUsage = rhi::MemoryUsage::gpuToCpu,
			.debugName = "gpuCullingStatsStaging",
		});
		frameUserData.visibility.drawCountStaging = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = sizeof(shaderio::GPUCullDrawCounts),
			.usage = rhi::BufferUsageFlags::transferDst,
			.memoryUsage = rhi::MemoryUsage::gpuToCpu,
			.debugName = "gpuCullingDrawCountStaging",
		});
		frameUserData.visibility.resultStaging = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = sizeof(uint32_t) * requiredCapacity,
			.usage = rhi::BufferUsageFlags::transferDst,
			.memoryUsage = rhi::MemoryUsage::gpuToCpu,
			.debugName = "gpuCullingResultStaging",
		});
		frameUserData.gpuCullingMeshCapacity = requiredCapacity;
		frameUserData.visibility.results.resize(requiredCapacity, shaderio::LGPUCullResultVisible);
		frameUserData.gpuCullingScratchObjects.resize(requiredCapacity);

		frameUserData.visibility.indirectBufferRHI = frameUserData.visibility.indirectBuffer;
		frameUserData.visibility.drawCountBufferRHI = frameUserData.visibility.drawCountBuffer;
		frameUserData.gpuCullingObjectBufferRHI = frameUserData.gpuCullingObjectBuffer;
		frameUserData.visibility.statsBufferRHI = frameUserData.visibility.statsBuffer;
		frameUserData.visibility.resultBufferRHI = frameUserData.visibility.resultBuffer;
#ifdef MGIP_OPAQUE_INSTANCING
		if (!frameUserData.gbufferMdiDrawArgumentTable.isNull() && !frameUserData.visibility.indirectBufferRHI.isNull())
		{
			const rhi::ArgumentWrite instances{
				.binding = shaderio::LBindOpaqueInstances, .type = rhi::ArgumentType::storageBuffer,
				.buffer = frameUserData.visibility.indirectBufferRHI
			};
			m_state.updateArgumentTable(frameUserData.gbufferMdiDrawArgumentTable, &instances, 1);
		}
#endif
	}

	void CullingStreams::updateGPUCullingBuffers(const FrameContext& frame, const RenderParams& params)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.UpdateGPUCullingBuffers");
		if (frame.frameIndex >= m_frames.m_perFrame.frameUserData.size())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frame.frameIndex];
		const bool useExternalPersistentObjects =
			params.visibilityInputs != nullptr
			&& params.visibilityInputs->usePersistentCullingObjects
			&& params.visibilityInputs->gpuCullObjectBuffer.isValid()
			&& params.visibilityInputs->objectCount > 0;
		const uint32_t objectCount = useExternalPersistentObjects
			                             ? params.visibilityInputs->objectCount
			                             : (params.gltfModel != nullptr
				                                ? static_cast<uint32_t>(params.gltfModel->meshes.size())
				                                : 0u);

		ensureGPUCullingBuffers(frameUserData, objectCount);

		if (frameUserData.gpuCullingObjectBuffer.isNull()
			|| frameUserData.visibility.indirectBuffer.isNull()
			|| frameUserData.visibility.drawCountBuffer.isNull()
			|| frameUserData.visibility.statsBuffer.isNull())
		{
			return;
		}

		frameUserData.useExternalGPUCullingObjectBuffer = useExternalPersistentObjects;
		// The external culling buffers are owned RHI handles published by
		// GPUSceneRegistry / GPUMeshletBuffer; mirror them directly each frame.
		frameUserData.externalGPUCullingObjectBufferRHI =
			useExternalPersistentObjects
				? params.visibilityInputs->gpuCullObjectBuffer
				: rhi::BufferHandle{};
		frameUserData.externalGPUCullingMeshletBufferRHI =
			useExternalPersistentObjects
				? params.visibilityInputs->gpuCullMeshletBuffer
				: rhi::BufferHandle{};
		frameUserData.externalGPUCullingSceneObjectBufferRHI =
			useExternalPersistentObjects
				? params.visibilityInputs->gpuCullSceneObjectBuffer
				: rhi::BufferHandle{};
		frameUserData.externalGPUCullingObjectBufferAddress =
			useExternalPersistentObjects ? params.visibilityInputs->gpuCullObjectBufferAddress : rhi::GpuPtr{};
		frameUserData.useExternalGPUCullingMeshletData =
			useExternalPersistentObjects
			&& frameUserData.externalGPUCullingMeshletBufferRHI.isValid()
			&& frameUserData.externalGPUCullingSceneObjectBufferRHI.isValid();
		frameUserData.gpuCullingSourceModel = useExternalPersistentObjects ? nullptr : params.gltfModel;
		frameUserData.gpuCullingObjectCount = objectCount;
		m_frames.m_externalGPUCullingOverlayObjects =
			useExternalPersistentObjects ? params.visibilityInputs->overlayObjects : nullptr;
		m_frames.m_externalGPUCullingOverlayObjectCount =
			useExternalPersistentObjects ? params.visibilityInputs->overlayObjectCount : 0;
		updateGPUCullingArgumentTable(frame.frameIndex);

		frameUserData.gpuCullingScratchObjects.resize(objectCount);
		auto& objects = frameUserData.gpuCullingScratchObjects;
		std::fill(objects.begin(), objects.end(), shaderio::GPUCullObject{});
		if (!useExternalPersistentObjects && params.gltfModel != nullptr)
		{
			for (uint32_t meshIndex = 0; meshIndex < objectCount; ++meshIndex)
			{
				const MeshRecord* meshRecord = m_peerAssets.m_resourceBinding.mesh != nullptr
					                               ? m_peerAssets.m_resourceBinding.mesh->tryGet(params.gltfModel->meshes[meshIndex])
					                               : nullptr;
				if (meshRecord == nullptr)
				{
					continue;
				}

				// Use pre-computed alphaMode from mesh
				uint32_t flags = shaderio::LGPUCullFlagFrustumCulling | shaderio::LGPUCullFlagOcclusionCulling;
				if (meshRecord->alphaMode == shaderio::LAlphaBlend)
				{
					flags = shaderio::LGPUCullFlagFrustumCulling | shaderio::LGPUCullFlagTransparent;
				}
				else if (meshRecord->alphaMode == shaderio::LAlphaMask)
				{
					flags |= shaderio::LGPUCullFlagAlphaMask;
				}

				objects[meshIndex] = shaderio::GPUCullObject{
					.sphereCenterRadius = glm::vec4(meshRecord->worldBoundsCenter, meshRecord->worldBoundsRadius),
					.indexCount = meshRecord->indexCount,
					.firstIndex = meshRecord->firstIndex,
					.vertexOffset = meshRecord->vertexOffset,
					.flags = flags,
				};
			}
		}

		if (!useExternalPersistentObjects && !objects.empty())
		{
			writeHostVisibleBuffer(m_runtime.device(), frameUserData.gpuCullingObjectBuffer, objects.data(),
			                       sizeof(shaderio::GPUCullObject) * objects.size());
		}



		auto uniforms = buildGPUCullingUniforms(params, objectCount);
#ifdef MGIP_OPAQUE_PROBE
		uniforms.cameraUp.w = opaque_probe::frontEndControl(m_frames.m_perFrame.frameCounter);
#elif defined(MGIP_OPAQUE_MATERIAL_ORDER)
		bool requestMaterialOrder = useExternalPersistentObjects;
#ifdef MGIP_FRAME_TRACE
		const auto frameNumber = m_frames.m_perFrame.frameCounter;
		// Mode 2 balances both paths within each four-frame span.
		const uint32_t index = static_cast<uint32_t>(frameNumber) - 1u;
		const uint32_t flip = ((index >> 2u) * 2654435769u) >> 31u;
		const bool sample = ((index ^ (index >> 1u) ^ flip) & 1u) != 0;
		requestMaterialOrder &= frame_trace::materialOrder == 1 || (frame_trace::materialOrder == 2 && sample);
		if (frame_trace::trace)
			std::fprintf(frame_trace::trace, "material_order %llu %u\n",
			             static_cast<unsigned long long>(frameNumber), unsigned(requestMaterialOrder));
#endif
		uniforms.cameraUp.w = requestMaterialOrder ? 1.0f : 0.0f;
#endif
		writeHostVisibleBuffer(m_runtime.device(), frameUserData.gpuCullingUniformBuffer, &uniforms, sizeof(uniforms));
	}

	void CullingStreams::ensureShadowCullingBuffers(PerFrameResources::FrameUserData& frameUserData,
	                                              uint32_t requiredMeshCount)
	{
		const uint32_t requiredCapacity = std::max(requiredMeshCount, 1u);
		if (frameUserData.shadowCullingMeshCapacity >= requiredCapacity)
		{
			return;
		}

		if (!frameUserData.shadowCullingObjectBuffer.isNull()
			|| !frameUserData.shadowCullingIndirectBuffer.isNull()
			|| !frameUserData.shadowCullingDrawDataBuffer.isNull())
		{
			// Mirror the GPU culling rule: shadow culling buffers participate in
			// submitted work across the frame ring, so expand them only after all
			// frame slots have retired.
			m_state.waitForAllFrameSlots();
		}
		if (!frameUserData.shadowCullingObjectBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.shadowCullingObjectBuffer);
		if (!frameUserData.shadowCullingIndirectBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.shadowCullingIndirectBuffer);
		if (!frameUserData.shadowCullingDrawDataBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.shadowCullingDrawDataBuffer);

		frameUserData.shadowCullingObjectBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = sizeof(shaderio::ShadowCullObject) * requiredCapacity,
			.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::shaderDeviceAddress,
			.memoryUsage = rhi::MemoryUsage::cpuToGpu,
			.allowGpuAddress = true,
			.debugName = "shadowCullingObjectBuffer",
		});
		frameUserData.shadowCullingIndirectBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = static_cast<uint64_t>(getGPUCullingIndirectCommandStride()) * requiredCapacity,
			.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::indirect
			       | rhi::BufferUsageFlags::transferDst
			       | rhi::BufferUsageFlags::shaderDeviceAddress,
			.memoryUsage = rhi::MemoryUsage::gpuOnly,
			.allowGpuAddress = true,
			.debugName = "shadowCullingIndirectBuffer",
		});
		frameUserData.shadowCullingDrawDataBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = sizeof(shaderio::DrawUniforms) * requiredCapacity,
			.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::shaderDeviceAddress,
			.memoryUsage = rhi::MemoryUsage::cpuToGpu,
			.allowGpuAddress = true,
			.debugName = "shadowCullingDrawDataBuffer",
		});
		frameUserData.shadowCullingMeshCapacity = requiredCapacity;
		frameUserData.shadowCullingScratchObjects.resize(requiredCapacity);
		frameUserData.shadowCullingScratchDrawData.resize(requiredCapacity);
		frameUserData.shadowCullingObjectBufferRHI = frameUserData.shadowCullingObjectBuffer;
		frameUserData.shadowCullingIndirectBufferRHI = frameUserData.shadowCullingIndirectBuffer;
		frameUserData.shadowCullingDrawDataBufferRHI = frameUserData.shadowCullingDrawDataBuffer;
		const uint32_t frameIndex = static_cast<uint32_t>(&frameUserData - m_frames.m_perFrame.frameUserData.data());
		updateShadowCullingArgumentTable(frameIndex);
		updateShadowCullingDrawDataArgumentTable(frameIndex);
	}

	void CullingStreams::updateShadowCullingArgumentTable(uint32_t frameIndex)
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size() || frameIndex >= m_state.m_device.shadowCullingArgumentTables.size()
			|| m_state.m_device.shadowCullingArgumentTables[frameIndex].isNull())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frameIndex];
		if (frameUserData.shadowCullingObjectBufferRHI.isNull() || frameUserData.shadowCullingIndirectBufferRHI.
			isNull())
		{
			return;
		}

		const std::array<rhi::ArgumentWrite, 2> writes{
			{
				rhi::ArgumentWrite{
					.binding = 0, .type = rhi::ArgumentType::storageBuffer,
					.buffer = frameUserData.shadowCullingObjectBufferRHI
				},
				rhi::ArgumentWrite{
					.binding = 1, .type = rhi::ArgumentType::storageBuffer,
					.buffer = frameUserData.shadowCullingIndirectBufferRHI,
					.accessIntent = rhi::ArgumentAccessIntent::readWrite
				},
			}
		};
		m_runtime.device().updateArgumentTable(m_state.m_device.shadowCullingArgumentTables[frameIndex], writes);
	}

	void CullingStreams::updateShadowCullingDrawDataArgumentTable(uint32_t frameIndex)
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frameIndex];
		rhi::BufferHandle drawDataBuffer = frameUserData.shadowCullingDrawDataBufferRHI;
		if (drawDataBuffer.isNull())
		{
			drawDataBuffer = frameUserData.transientBufferRHI;
		}
		if (drawDataBuffer.isNull())
		{
			return;
		}

		const rhi::ArgumentWrite drawDataWrite{
			.binding = shaderio::LBindDrawModelMdi,
			.type = rhi::ArgumentType::storageBuffer,
			.buffer = drawDataBuffer,
			.offset = 0,
			.size = 0,
		};
		for (uint32_t cascadeIndex = 0; cascadeIndex < shaderio::LCascadeCount; ++cascadeIndex)
		{
			const rhi::ArgumentTableHandle drawArgumentTableHandle = getCSMShadowMDIDrawArgumentTable(
				frameIndex, cascadeIndex);
			if (drawArgumentTableHandle.isNull())
			{
				continue;
			}
			m_state.updateArgumentTable(drawArgumentTableHandle, &drawDataWrite, 1);
		}
	}

	void CullingStreams::ensureGBufferMdiDrawDataBuffer(PerFrameResources::FrameUserData& frameUserData,
	                                                  uint32_t requiredDrawCount)
	{
		const uint32_t requiredCapacity = std::max(requiredDrawCount, 1u);
		if (frameUserData.gbufferMdiDrawCapacity >= requiredCapacity)
		{
			return;
		}

		const uint32_t frameIndex = static_cast<uint32_t>(&frameUserData - m_frames.m_perFrame.frameUserData.data());
		ASSERT(m_runtime.frameScheduler.frameCount() != 0
		       && frameIndex == m_runtime.frameScheduler.currentFrameIndex(),
		       "GBuffer MDI draw-data growth must target the retired current frame slot");

		if (!frameUserData.gbufferMdiDrawDataBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.gbufferMdiDrawDataBuffer);
		frameUserData.gbufferMdiDrawDataBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = sizeof(GBufferRecord) * requiredCapacity,
			.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::shaderDeviceAddress,
			.memoryUsage = rhi::MemoryUsage::cpuToGpu,
			.allowGpuAddress = true,
			.debugName = "gbufferMdiDrawDataBuffer",
		});
		frameUserData.gbufferMdiDrawCapacity = requiredCapacity;
		frameUserData.gbufferMdiDrawDataBufferRHI = frameUserData.gbufferMdiDrawDataBuffer;

		updateGBufferMdiDrawDataArgumentTable(frameIndex);
	}

	void CullingStreams::ensureMdiDrawDataBuffer(PerFrameResources::FrameUserData& frameUserData,
	                                           uint32_t requiredDrawCount)
	{
		const uint32_t requiredCapacity = std::max(requiredDrawCount, 1u);
		if (frameUserData.mdiDrawCapacity >= requiredCapacity)
		{
			return;
		}

		const uint32_t frameIndex = static_cast<uint32_t>(&frameUserData - m_frames.m_perFrame.frameUserData.data());
		ASSERT(m_runtime.frameScheduler.frameCount() != 0
		       && frameIndex == m_runtime.frameScheduler.currentFrameIndex(),
		       "MDI draw-data growth must target the retired current frame slot");

		if (!frameUserData.mdiDrawDataBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.mdiDrawDataBuffer);
		frameUserData.mdiDrawDataBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = sizeof(shaderio::DrawUniforms) * requiredCapacity,
			.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::shaderDeviceAddress,
			.memoryUsage = rhi::MemoryUsage::cpuToGpu,
			.allowGpuAddress = true,
			.debugName = "mdiDrawDataBuffer",
		});
		frameUserData.mdiDrawCapacity = requiredCapacity;
		frameUserData.mdiDrawDataBufferRHI = frameUserData.mdiDrawDataBuffer;

		updateMdiDrawDataArgumentTable(frameIndex);
	}

	void CullingStreams::ensureDepthMdiDrawDataBuffer(PerFrameResources::FrameUserData& frameUserData,
	                                                uint32_t requiredDrawCount)
	{
		const uint32_t requiredCapacity = std::max(requiredDrawCount, 1u);
		if (frameUserData.depthMdiDrawCapacity >= requiredCapacity)
		{
			return;
		}

		const uint32_t frameIndex = static_cast<uint32_t>(&frameUserData - m_frames.m_perFrame.frameUserData.data());
		ASSERT(m_runtime.frameScheduler.frameCount() != 0
		       && frameIndex == m_runtime.frameScheduler.currentFrameIndex(),
		       "Depth MDI draw-data growth must target the retired current frame slot");

		if (!frameUserData.depthMdiDrawDataBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.depthMdiDrawDataBuffer);
		frameUserData.depthMdiDrawDataBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = sizeof(shaderio::DrawUniforms) * requiredCapacity,
			.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::shaderDeviceAddress,
			.memoryUsage = rhi::MemoryUsage::cpuToGpu,
			.allowGpuAddress = true,
			.debugName = "depthMdiDrawDataBuffer",
		});
		frameUserData.depthMdiDrawCapacity = requiredCapacity;
		frameUserData.depthMdiDrawDataBufferRHI = frameUserData.depthMdiDrawDataBuffer;

		updateDepthMdiDrawDataArgumentTable(frameIndex);
	}

	void CullingStreams::ensurePersistentIndirectStreamBuffer(PerFrameResources::FrameUserData& frameUserData,
	                                                                 uint32_t requiredDrawCount)
	{
		const uint32_t requiredCapacity = std::max(requiredDrawCount, 1u);
		if (frameUserData.persistentIndirectStreamCapacity >= requiredCapacity)
		{
			return;
		}

		if (!frameUserData.persistentIndirectStreamBuffer.isNull())
		{
			m_state.waitForAllFrameSlots();
		}

		if (!frameUserData.persistentIndirectStreamBuffer.isNull()) m_runtime.device().destroyBuffer(frameUserData.persistentIndirectStreamBuffer);
		frameUserData.persistentIndirectStreamBuffer = m_runtime.device().createBuffer(rhi::BufferDesc{
			.size = static_cast<uint64_t>(getGPUCullingIndirectCommandStride()) * requiredCapacity,
			.usage = rhi::BufferUsageFlags::indirect | rhi::BufferUsageFlags::storage
			       | rhi::BufferUsageFlags::shaderDeviceAddress,
			.memoryUsage = rhi::MemoryUsage::gpuOnly,
			.allowGpuAddress = true,
			.debugName = "persistentIndirectStreamBuffer",
		});
		frameUserData.persistentIndirectStreamCapacity = requiredCapacity;
		frameUserData.persistentIndirectStreamBufferRHI = frameUserData.persistentIndirectStreamBuffer;
	}

	void CullingStreams::updateGBufferMdiDrawDataArgumentTable(uint32_t frameIndex)
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frameIndex];
		if (frameUserData.gbufferMdiDrawDataBuffer.isNull())
		{
			return;
		}

		const rhi::ArgumentTableHandle drawArgumentTableHandle = getGBufferMDIDrawArgumentTable(frameIndex);
		if (drawArgumentTableHandle.isNull())
		{
			return;
		}

		const rhi::ArgumentWrite drawDataWrite{
			.binding = shaderio::LBindDrawModelMdi,
			.type = rhi::ArgumentType::storageBuffer,
			.buffer = frameUserData.gbufferMdiDrawDataBufferRHI,
			.offset = 0,
			.size = 0,
		};
#ifdef MGIP_OPAQUE_INSTANCING
		// Table creation can also follow buffer creation on a scene rebuild.
		const rhi::ArgumentWrite instances{
			.binding = shaderio::LBindOpaqueInstances, .type = rhi::ArgumentType::storageBuffer,
			.buffer = frameUserData.visibility.indirectBufferRHI.isNull()
				? frameUserData.gbufferMdiDrawDataBufferRHI : frameUserData.visibility.indirectBufferRHI
		};
		m_state.updateArgumentTable(drawArgumentTableHandle, &instances, 1);
#endif
		m_state.updateArgumentTable(drawArgumentTableHandle, &drawDataWrite, 1);
	}

	void CullingStreams::updateMdiDrawDataArgumentTable(uint32_t frameIndex)
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frameIndex];
		if (frameUserData.mdiDrawDataBuffer.isNull())
		{
			return;
		}

		const rhi::ArgumentTableHandle drawArgumentTableHandle = getMDIDrawArgumentTable(frameIndex);
		if (drawArgumentTableHandle.isNull())
		{
			return;
		}

		const rhi::ArgumentWrite drawDataWrite{
			.binding = shaderio::LBindDrawModelMdi,
			.type = rhi::ArgumentType::storageBuffer,
			.buffer = frameUserData.mdiDrawDataBufferRHI,
			.offset = 0,
			.size = 0,
		};
		m_state.updateArgumentTable(drawArgumentTableHandle, &drawDataWrite, 1);
	}

	void CullingStreams::updateDepthMdiDrawDataArgumentTable(uint32_t frameIndex)
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frameIndex];
		if (frameUserData.depthMdiDrawDataBuffer.isNull())
		{
			return;
		}

		const rhi::ArgumentTableHandle drawArgumentTableHandle = getDepthMDIDrawArgumentTable(frameIndex);
		if (drawArgumentTableHandle.isNull())
		{
			return;
		}

		const rhi::ArgumentWrite drawDataWrite{
			.binding = shaderio::LBindDrawModelMdi,
			.type = rhi::ArgumentType::storageBuffer,
			.buffer = frameUserData.depthMdiDrawDataBufferRHI,
			.offset = 0,
			.size = 0,
		};
		m_state.updateArgumentTable(drawArgumentTableHandle, &drawDataWrite, 1);
	}

	void CullingStreams::updateShadowCullingBuffers(const FrameContext& frame, const RenderParams& params, const RenderSceneView* sceneView)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.UpdateShadowCullingBuffers");
		struct ShadowCullingSource
		{
			const MeshHandle* meshHandles{nullptr};
			uint32_t meshHandleCount{0};
			const ShadowPackedMesh* shadowPackedMeshes{nullptr};
			uint32_t shadowPackedMeshCount{0};
		};

		if (frame.frameIndex >= m_frames.m_perFrame.frameUserData.size())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frame.frameIndex];
		ShadowCullingSource source{};
		if (sceneView != nullptr)
		{
			if (sceneView->meshHandles == nullptr || sceneView->shadowPackedMeshes ==
				nullptr)
			{
				return;
			}

			source.meshHandles = sceneView->meshHandles;
			source.meshHandleCount = sceneView->meshHandleCount;
			source.shadowPackedMeshes = sceneView->shadowPackedMeshes;
			source.shadowPackedMeshCount = sceneView->shadowPackedMeshCount;
		}
		else if (params.gltfModel != nullptr)
		{
			source.meshHandles = params.gltfModel->meshes.data();
			source.meshHandleCount = static_cast<uint32_t>(params.gltfModel->meshes.size());
			source.shadowPackedMeshes = params.gltfModel->shadowPackedMeshes.data();
			source.shadowPackedMeshCount = static_cast<uint32_t>(params.gltfModel->shadowPackedMeshes.size());
		}

		const uint32_t objectCount = source.shadowPackedMeshCount;

		ensureShadowCullingBuffers(frameUserData, objectCount);

		if (frameUserData.shadowCullingObjectBuffer.isNull()
			|| frameUserData.shadowCullingDrawDataBuffer.isNull())
		{
			return;
		}

		if (objectCount == 0 || source.meshHandles == nullptr || source.shadowPackedMeshes == nullptr)
		{
			return;
		}

		frameUserData.shadowCullingScratchObjects.resize(objectCount);
		frameUserData.shadowCullingScratchDrawData.resize(objectCount);
		auto& objects = frameUserData.shadowCullingScratchObjects;
		auto& drawData = frameUserData.shadowCullingScratchDrawData;
		std::fill(objects.begin(), objects.end(), shaderio::ShadowCullObject{});
		std::fill(drawData.begin(), drawData.end(), shaderio::DrawUniforms{});

		for (uint32_t meshIndex = 0; meshIndex < objectCount; ++meshIndex)
		{
			const ShadowPackedMesh& packedMesh = source.shadowPackedMeshes[meshIndex];
			if (packedMesh.meshIndex >= source.meshHandleCount)
			{
				continue;
			}

			const MeshHandle meshHandle = source.meshHandles[packedMesh.meshIndex];
			const MeshRecord* meshRecord = nullptr;
			if (meshRecord == nullptr && m_peerAssets.m_resourceBinding.mesh != nullptr)
				meshRecord = m_peerAssets.m_resourceBinding.mesh->tryGet(meshHandle);
			if (meshRecord == nullptr)
			{
				continue;
			}

			const glm::vec4 casterBounds = packedMesh.boundsSphere.w > 0.0f
				                               ? packedMesh.boundsSphere
				                               : glm::vec4(meshRecord->worldBoundsCenter,
				                                           meshRecord->worldBoundsRadius);
			objects[meshIndex] = shaderio::ShadowCullObject{
				.sphereCenterRadius = casterBounds,
				.indexCount = packedMesh.indexCount,
				.firstIndex = packedMesh.firstIndex,
				.vertexOffset = packedMesh.vertexOffset,
				.firstInstance = meshIndex,
			};
			drawData[meshIndex] = packedMesh.boundsSphere.w > 0.0f
				                      ? packedMesh.drawData
				                      : SceneAssetResources::buildShadowDrawUniforms(*meshRecord);
		}

		if (objectCount > 0)
		{
			writeHostVisibleBuffer(m_runtime.device(), frameUserData.shadowCullingObjectBuffer, objects.data(),
			                       sizeof(shaderio::ShadowCullObject) * objectCount);
			writeHostVisibleBuffer(m_runtime.device(), frameUserData.shadowCullingDrawDataBuffer, drawData.data(),
			                       sizeof(shaderio::DrawUniforms) * objectCount);
		}
	}

	void CullingStreams::cacheGPUCullingStats(const FrameContext& frame, bool readOverlayObjects)
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.CacheGPUCullingStats");
		const uint32_t frameIndex = frame.frameIndex;
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size())
		{
			return;
		}

		// Read the most recently submitted slot, never the slot being recorded now. Its staging copy
		// was written by a submission that has been queued; it is only read once isComplete() reports
		// that submission finished. Non-blocking: a pending slot is a skipped read, not a wait.
		const uint32_t slotCount = m_runtime.frameScheduler.frameCount();
		if (slotCount == 0 || frameIndex >= slotCount || frameIndex >= m_frames.m_frameSlotSubmissions.size())
		{
			return;
		}
		const uint32_t readSlot = (frameIndex + slotCount - 1u) % slotCount;
		const rhi::SubmissionToken readToken = m_frames.m_frameSlotSubmissions[readSlot];
		if (!readToken.isValid())
		{
			// Slot never submitted: no data yet. This is not a read failure.
			return;
		}
		if (!m_runtime.frameScheduler.queue().isComplete(readToken))
		{
			// Not a failure: the slot still has work in flight. Counted so a runbook can
			// tell "no data yet" from "readback broken".
			++m_frames.m_visibilityResources.readFailures;
			++m_frames.m_visibilityResources.diagnostics.readbacksPending;
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[readSlot];
		void* statsMapped = frameUserData.visibility.statsStaging.isNull()
			? nullptr : m_runtime.device().mapBuffer(frameUserData.visibility.statsStaging);
		if (statsMapped == nullptr || !m_runtime.device().invalidateMappedBufferRange(
            frameUserData.visibility.statsStaging, 0, sizeof(shaderio::GPUCullStats)))
		{
			++m_frames.m_visibilityResources.readFailures;
			return;
		}

		// Stage-then-read: the staging copies are gpuToCpu and therefore HOST_COHERENT on Vulkan.
		shaderio::GPUCullStats statsSnapshot{};
		std::memcpy(&statsSnapshot, statsMapped, sizeof(statsSnapshot));

		shaderio::GPUCullDrawCounts drawCountSnapshot{};
		if (!frameUserData.visibility.drawCountStaging.isNull())
		{
			void* drawCountMapped = m_runtime.device().mapBuffer(frameUserData.visibility.drawCountStaging);
			if (drawCountMapped == nullptr || !m_runtime.device().invalidateMappedBufferRange(
                frameUserData.visibility.drawCountStaging, 0, sizeof(shaderio::GPUCullDrawCounts)))
			{
				++m_frames.m_visibilityResources.readFailures;
				return;
			}
			std::memcpy(&drawCountSnapshot, drawCountMapped, sizeof(drawCountSnapshot));
		}

        if (statsSnapshot.totalCount > getGPUCullingObjectCount(readSlot)
            || statsSnapshot.visibleCount > statsSnapshot.totalCount)
        {
            ++m_frames.m_visibilityResources.readFailures;
            m_frames.m_visibilityResources.valid = false;
            return;
        }
		m_frames.m_visibilityResources.stats = statsSnapshot;
		m_frames.m_visibilityResources.drawCounts = drawCountSnapshot;
		m_frames.m_visibilityResources.valid = true;
		++m_frames.m_visibilityResources.diagnostics.readbacks;
		m_frames.m_visibilityResources.diagnostics.readbackAgeFrames = 1;

		m_frames.m_visibilityResources.overlayObjects.clear();
		if (!readOverlayObjects)
		{
			return;
		}
		if (frameUserData.visibility.resultStaging.isNull() || frameUserData.visibility.results.empty())
		{
			return;
		}

		{
			void* resultMapped = m_runtime.device().mapBuffer(frameUserData.visibility.resultStaging);
			if (resultMapped == nullptr)
			{
				return;
			}
			std::memcpy(frameUserData.visibility.results.data(),
			            resultMapped,
			            sizeof(uint32_t) * frameUserData.visibility.results.size());
		}

		const size_t objectCount = std::min<size_t>(m_frames.m_visibilityResources.stats.totalCount,
		                                            frameUserData.visibility.results.size());
		m_frames.m_visibilityResources.overlayObjects.reserve(objectCount);
		if (objectCount == 0)
		{
			return;
		}

		const shaderio::GPUCullObject* objectData = nullptr;
		if (frameUserData.useExternalGPUCullingObjectBuffer)
		{
			objectData = m_frames.m_externalGPUCullingOverlayObjects;
			if (objectData == nullptr)
			{
				return;
			}
		}
		else
		{
			if (frameUserData.gpuCullingObjectBuffer.isNull())
			{
				return;
			}

			void* objMapped = m_runtime.device().mapBuffer(frameUserData.gpuCullingObjectBuffer);
			if (objMapped == nullptr)
			{
				return;
			}
			// cpuToGpu memory is HOST_COHERENT — no vmaInvalidateAllocation needed.
			objectData = static_cast<const shaderio::GPUCullObject*>(objMapped);
		}

		const size_t safeObjectCount = frameUserData.useExternalGPUCullingObjectBuffer
			                               ? std::min<size_t>(objectCount, m_frames.m_externalGPUCullingOverlayObjectCount)
			                               : objectCount;
		{
			for (size_t objectIndex = 0; objectIndex < safeObjectCount; ++objectIndex)
			{
				const shaderio::GPUCullObject& object = objectData[objectIndex];
				if (object.indexCount == 0u && object.sphereCenterRadius.w == 0.0f)
				{
					continue;
				}

				m_frames.m_visibilityResources.overlayObjects.push_back(GPUCullOverlayObject{
					.center = glm::vec3(object.sphereCenterRadius),
					.radius = object.sphereCenterRadius.w,
					.flags = object.flags,
					.result = frameUserData.visibility.results[objectIndex],
				});
			}
		}
	}

	void CullingStreams::createGPUCullingResources()
	{
		const uint32_t frameCount = std::max<uint32_t>(1u, static_cast<uint32_t>(m_frames.m_perFrame.frameUserData.size()));

		// Wave 9 (step 3): the 9-binding culling descriptor layout is now an RHI ArgumentLayout
		// (binding 5 is a SAMPLED_IMAGE array of LDepthPyramidMaxMips), and each per-frame set is
		// an RHI ArgumentTable handle. updateGPUCullingArgumentTable writes
		// them via updateArgumentTable. The compute pipeline layout (step 4 migrates it) is still
		// native but sourced from the RHI-owned descriptor-set layout.
		const std::vector<rhi::ArgumentBinding> layoutEntries{
			makeArgumentBinding(0, rhi::BindlessResourceType::storageBuffer, 1, rhi::ResourceVisibility::compute),
			makeArgumentBinding(1, rhi::BindlessResourceType::storageBuffer, 1, rhi::ResourceVisibility::compute),
			makeArgumentBinding(2, rhi::BindlessResourceType::storageBuffer, 1, rhi::ResourceVisibility::compute),
			makeArgumentBinding(3, rhi::BindlessResourceType::storageBuffer, 1, rhi::ResourceVisibility::compute),
			makeArgumentBinding(4, rhi::BindlessResourceType::storageBuffer, 1, rhi::ResourceVisibility::compute),
			makeArgumentBinding(5, rhi::BindlessResourceType::sampledImage, shaderio::LDepthPyramidMaxMips,
			                    rhi::ResourceVisibility::compute),
			makeArgumentBinding(6, rhi::BindlessResourceType::uniformBuffer, 1, rhi::ResourceVisibility::compute),
			makeArgumentBinding(7, rhi::BindlessResourceType::storageBuffer, 1, rhi::ResourceVisibility::compute),
			makeArgumentBinding(8, rhi::BindlessResourceType::storageBuffer, 1, rhi::ResourceVisibility::compute),
		};
		const rhi::ArgumentLayoutHandle cullingLayout = m_frames.m_cullingBindings.layout(m_runtime.device(), layoutEntries, "gpu-culling");

		m_state.m_device.gpuCullingArgumentTables.assign(frameCount, rhi::ArgumentTableHandle{});
		for (uint32_t frameIndex = 0; frameIndex < frameCount; ++frameIndex)
		{
			m_state.m_device.gpuCullingArgumentTables[frameIndex] = m_frames.m_cullingBindings.persistent(m_runtime.device(), cullingLayout, "gpu-culling");
		}

		for (uint32_t frameIndex = 0; frameIndex < frameCount; ++frameIndex)
		{
			updateGPUCullingArgumentTable(frameIndex);
		}
	}

	void CullingStreams::createShadowCullingResources()
	{
		const uint32_t frameCount = std::max<uint32_t>(1u, static_cast<uint32_t>(m_frames.m_perFrame.frameUserData.size()));

		// Wave 9 (shadowCulling RHI migration): the 2-binding descriptor layout is an RHI
		// ArgumentLayout and each per-frame set an ArgumentTable; the pipeline layout is an RHI
		// VulkanPipelineLayout carrying the ShadowCullPushConstants range. Isomorphic to gpuCulling.
		const std::vector<rhi::ArgumentBinding> layoutEntries{
			makeArgumentBinding(0, rhi::BindlessResourceType::storageBuffer, 1, rhi::ResourceVisibility::compute),
			makeArgumentBinding(1, rhi::BindlessResourceType::storageBuffer, 1, rhi::ResourceVisibility::compute),
		};
		const rhi::ArgumentLayoutHandle shadowLayout =
			m_frames.m_cullingBindings.layout(m_runtime.device(), layoutEntries, "shadow-culling");

		m_state.m_device.shadowCullingArgumentTables.assign(frameCount, rhi::ArgumentTableHandle{});
		for (uint32_t frameIndex = 0; frameIndex < frameCount; ++frameIndex)
		{
			m_state.m_device.shadowCullingArgumentTables[frameIndex] = m_frames.m_cullingBindings.persistent(m_runtime.device(), shadowLayout, "shadow-culling");
		}

		for (uint32_t frameIndex = 0; frameIndex < frameCount; ++frameIndex)
		{
			updateShadowCullingArgumentTable(frameIndex);
		}
	}

	void CullingStreams::updateGPUCullingArgumentTable(uint32_t frameIndex)
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size() || frameIndex >= m_state.m_device.gpuCullingArgumentTables.size()
			|| m_state.m_device.gpuCullingArgumentTables[frameIndex].isNull())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frameIndex];
		// binding 0/7/8 resolve to either the external persistent buffers or the per-frame native
		// object buffer (step 2 mirrored both as RHI handles), exactly like the native path did.
		const rhi::BufferHandle objectHandle =
			frameUserData.useExternalGPUCullingObjectBuffer
				? frameUserData.externalGPUCullingObjectBufferRHI
				: frameUserData.gpuCullingObjectBufferRHI;
		const rhi::BufferHandle meshletHandle =
			frameUserData.useExternalGPUCullingMeshletData
				? frameUserData.externalGPUCullingMeshletBufferRHI
				: objectHandle;
		const rhi::BufferHandle sceneObjectHandle =
			frameUserData.useExternalGPUCullingMeshletData
				? frameUserData.externalGPUCullingSceneObjectBufferRHI
				: objectHandle;
		if (objectHandle.isNull()
			|| meshletHandle.isNull()
			|| sceneObjectHandle.isNull()
			|| frameUserData.visibility.indirectBufferRHI.isNull()
			|| frameUserData.visibility.drawCountBufferRHI.isNull()
			|| frameUserData.visibility.statsBufferRHI.isNull()
			|| frameUserData.gpuCullingUniformBufferRHI.isNull()
			|| frameUserData.visibility.resultBufferRHI.isNull())
		{
			return;
		}

		const SceneTargetView& sceneTargets = m_peerTargets.m_swapchainDependent.sceneTargets;
		const uint32_t mipCount = sceneTargets.depthPyramidMipCount;
		if (mipCount == 0)
		{
			return;
		}

		std::vector<rhi::ArgumentWrite> writes;
		writes.reserve(8 + shaderio::LDepthPyramidMaxMips);
		writes.push_back(rhi::ArgumentWrite{
			.binding = 0, .type = rhi::ArgumentType::storageBuffer, .buffer = objectHandle
		});
		writes.push_back(rhi::ArgumentWrite{
			.binding = 1, .type = rhi::ArgumentType::storageBuffer, .buffer = frameUserData.visibility.indirectBufferRHI,
			.accessIntent = rhi::ArgumentAccessIntent::readWrite
		});
		writes.push_back(rhi::ArgumentWrite{
			.binding = 2, .type = rhi::ArgumentType::storageBuffer, .buffer = frameUserData.visibility.statsBufferRHI,
			.size = sizeof(shaderio::GPUCullStats),
			.accessIntent = rhi::ArgumentAccessIntent::readWrite
		});
		writes.push_back(rhi::ArgumentWrite{
			.binding = 3, .type = rhi::ArgumentType::storageBuffer, .buffer = frameUserData.visibility.resultBufferRHI,
			.accessIntent = rhi::ArgumentAccessIntent::readWrite
		});
		writes.push_back(rhi::ArgumentWrite{
			.binding = 4, .type = rhi::ArgumentType::storageBuffer,
			.buffer = frameUserData.visibility.drawCountBufferRHI, .size = drawCountBytes,
			.accessIntent = rhi::ArgumentAccessIntent::readWrite
		});
		for (uint32_t i = 0; i < static_cast<uint32_t>(shaderio::LDepthPyramidMaxMips); ++i)
		{
			writes.push_back(rhi::ArgumentWrite{
				.binding = 5,
				.arrayElement = i,
				.type = rhi::ArgumentType::sampledTexture,
				.textureView = sceneTargets.getDepthPyramidMipView(std::min(i, mipCount - 1u)),
			});
		}
		writes.push_back(rhi::ArgumentWrite{
			.binding = 6, .type = rhi::ArgumentType::uniformBuffer, .buffer = frameUserData.gpuCullingUniformBufferRHI,
			.size = sizeof(shaderio::GPUCullingUniforms)
		});
		writes.push_back(rhi::ArgumentWrite{
			.binding = 7, .type = rhi::ArgumentType::storageBuffer, .buffer = meshletHandle
		});
		writes.push_back(rhi::ArgumentWrite{
			.binding = 8, .type = rhi::ArgumentType::storageBuffer, .buffer = sceneObjectHandle
		});

		m_runtime.device().updateArgumentTable(m_state.m_device.gpuCullingArgumentTables[frameIndex], writes);
	}

	shaderio::GPUCullingUniforms CullingStreams::buildGPUCullingUniforms(const RenderParams& params,
	                                                                   uint32_t objectCount) const
	{
		shaderio::GPUCullingUniforms uniforms{};
		// Hi-Z mip zero reduces 2x2 scene-depth texels, before upscaling.
		// Only the geometric LOD error budget is in output pixels.
		const auto& targets = m_peerTargets.m_swapchainDependent.sceneTargets;
		const rhi::Extent2D screenExtent = targets.renderExtent;
		const rhi::Extent2D pyramidExtent = m_peerTargets.m_swapchainDependent.sceneTargets.depthPyramidExtent;
		const uint32_t mipCount =
			std::min<uint32_t>(m_peerTargets.m_swapchainDependent.sceneTargets.depthPyramidMipCount,
			                   shaderio::LDepthPyramidMaxMips);

		shaderio::CameraUniforms camera{};
		const shaderio::CameraUniforms* cullCamera =
			params.cullingCameraUniforms != nullptr ? params.cullingCameraUniforms : params.cameraUniforms;
		if (cullCamera != nullptr)
		{
			camera = *cullCamera;
		}
		else
		{
			camera.view = glm::lookAt(glm::vec3(8.0f, 2.0f, 0.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
			camera.projection = clipspace::makePerspectiveProjection(
				glm::radians(45.0f), 16.0f / 9.0f, 0.1f, 100.0f,
				clipspace::getProjectionConvention(toClipSpaceBackend(m_state.m_backend)));
			camera.viewProjection = camera.projection * camera.view;
			camera.inverseViewProjection = glm::inverse(camera.viewProjection);
			camera.unjitteredViewProjection = camera.viewProjection;
			camera.unjitteredInverseViewProjection = camera.inverseViewProjection;
			camera.prevUnjitteredViewProjection = camera.viewProjection;
			camera.prevJitteredViewProjection = camera.viewProjection;
			camera.cameraPosition = glm::vec3(8.0f, 2.0f, 0.0f);
		}

		const glm::mat4 inverseView = glm::inverse(camera.view);
		const auto frustumPlanes = extractFrustumPlanes(camera.viewProjection);

#ifdef MGIP_GPU_SKINNING
		uniforms.dynamicBounds = params.dynamicCasterBounds;
#endif
		uniforms.viewMatrix = camera.view;
		uniforms.projectionMatrix = camera.projection;
		uniforms.viewProjectionMatrix = camera.viewProjection;
		for (uint32_t planeIndex = 0; planeIndex < shaderio::LGPUCullingFrustumPlaneCount; ++planeIndex)
		{
			uniforms.frustumPlanes[planeIndex] = frustumPlanes[planeIndex];
		}
		uniforms.cameraRight = glm::vec4(glm::normalize(glm::vec3(inverseView[0])), 0.0f);
#if defined(MGIP_TILE_DEFERRED) && defined(MGIP_RASTER_LOD)
		uniforms.cameraRight.w = camera.shadowDirectionAndSlopeBias.x;
#endif
		uniforms.cameraUp = glm::vec4(glm::normalize(glm::vec3(inverseView[1])), 0.0f);
		uniforms.screenSizeAndPyramidSize =
			glm::vec4(static_cast<float>(screenExtent.width),
			          static_cast<float>(screenExtent.height),
			          static_cast<float>(pyramidExtent.width),
			          static_cast<float>(pyramidExtent.height));
		uniforms.cullingInfo = glm::vec4(static_cast<float>(objectCount),
		                                 static_cast<float>(mipCount),
		                                 params.debugOptions.enableGPUOcclusionCulling ? 1.0f : 0.0f,
		                                 2e-3f);
		const bool meshletCulling =
			params.visibilityInputs != nullptr
			&& params.visibilityInputs->gpuCullMeshletBuffer.isValid()
			&& params.visibilityInputs->gpuCullSceneObjectBuffer.isValid();
		uniforms.cullingControls = glm::vec4(params.debugOptions.enableGPUFrustumCulling ? 1.0f : 0.0f,
		                                     params.debugOptions.enableGPUOcclusionCulling ? 1.0f : 0.0f,
		                                     meshletCulling ? 1.0f : 0.0f,
		                                     (meshletCulling && params.debugOptions.enableGPUMeshletConeCulling)
			                                     ? 1.0f
			                                     : 0.0f);
		uniforms.cameraPositionAndMeshletInfo =
			glm::vec4(camera.cameraPosition, static_cast<float>(targets.displayExtent.height));
		if (std::getenv("MGIP_CAM_TRACE") != nullptr)
		{
			static int logged = 0;
			if (logged < 2)
			{
				++logged;
				LOGI("[CamTrace] pos=(%.2f,%.2f,%.2f) vpRow3=(%.3f,%.3f,%.3f,%.3f) proj11=%.3f",
				     camera.cameraPosition.x, camera.cameraPosition.y, camera.cameraPosition.z,
				     camera.viewProjection[3][0], camera.viewProjection[3][1],
				     camera.viewProjection[3][2], camera.viewProjection[3][3],
				     camera.projection[1][1]);
			}
		}
		if (std::getenv("MGIP_CULL_TRACE") != nullptr)
		{
			static int logged = 0;
			if (logged < 3)
			{
				++logged;
				LOGI("[CullTrace] uniforms objectCount=%.0f frustum=%.0f occlusion=%.0f meshlet=%.0f cone=%.0f "
				     "meshletBuf=%d sceneObjBuf=%d",
				     uniforms.cullingInfo.x, uniforms.cullingControls.x, uniforms.cullingControls.y,
				     uniforms.cullingControls.z, uniforms.cullingControls.w,
				     (params.visibilityInputs != nullptr
				      && params.visibilityInputs->gpuCullMeshletBuffer.isValid()) ? 1 : 0,
				     (params.visibilityInputs != nullptr
				      && params.visibilityInputs->gpuCullSceneObjectBuffer.isValid()) ? 1 : 0);
			}
		}
		return uniforms;
	}


	rhi::GpuPtr CullingStreams::getGPUCullingResultBufferAddress(uint32_t frameIndex) const
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size())
		{
			return {};
		}
		return m_runtime.device().getBufferGpuAddress(m_frames.m_perFrame.frameUserData[frameIndex].visibility.resultBuffer);
	}
	uint32_t CullingStreams::getGPUCullingObjectCount(uint32_t frameIndex) const
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size())
		{
			return 0;
		}
		return m_frames.m_perFrame.frameUserData[frameIndex].gpuCullingObjectCount;
	}

	rhi::BufferHandle CullingStreams::getGPUCullingIndirectBufferRHIHandle(uint32_t frameIndex) const
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size()) return {};
		return m_frames.m_perFrame.frameUserData[frameIndex].visibility.indirectBufferRHI;
	}

	rhi::BufferHandle CullingStreams::getGPUCullingDrawCountBufferRHIHandle(uint32_t frameIndex) const
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size()) return {};
		return m_frames.m_perFrame.frameUserData[frameIndex].visibility.drawCountBufferRHI;
	}

	rhi::BufferHandle CullingStreams::getGPUCullingStatsBufferRHIHandle(uint32_t frameIndex) const
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size()) return {};
		return m_frames.m_perFrame.frameUserData[frameIndex].visibility.statsBufferRHI;
	}

	rhi::BufferHandle CullingStreams::getGPUCullingResultBufferRHIHandle(uint32_t frameIndex) const
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size()) return {};
		return m_frames.m_perFrame.frameUserData[frameIndex].visibility.resultBufferRHI;
	}

	rhi::BufferHandle CullingStreams::getGPUCullingStatsStagingHandle(uint32_t frameIndex) const
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size()) return {};
		return m_frames.m_perFrame.frameUserData[frameIndex].visibility.statsStaging;
	}

	rhi::BufferHandle CullingStreams::getGPUCullingDrawCountStagingHandle(uint32_t frameIndex) const
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size()) return {};
		return m_frames.m_perFrame.frameUserData[frameIndex].visibility.drawCountStaging;
	}

	rhi::BufferHandle CullingStreams::getGPUCullingResultStagingHandle(uint32_t frameIndex) const
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size()) return {};
		return m_frames.m_perFrame.frameUserData[frameIndex].visibility.resultStaging;
	}

	uint32_t CullingStreams::getGPUCullingResultCount(uint32_t frameIndex) const
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size()) return 0u;
		return static_cast<uint32_t>(m_frames.m_perFrame.frameUserData[frameIndex].visibility.results.size());
	}

	rhi::BufferHandle CullingStreams::getPreviousGPUCullingIndirectBufferRHIHandle(uint32_t currentFrameIndex) const
	{
		const uint32_t frameCount = static_cast<uint32_t>(m_frames.m_perFrame.frameUserData.size());
		if (frameCount == 0 || currentFrameIndex >= frameCount || m_frames.m_perFrame.frameCounter <= 1) return {};
		const uint32_t previousFrameIndex = (currentFrameIndex + frameCount - 1u) % frameCount;
		return m_frames.m_perFrame.frameUserData[previousFrameIndex].visibility.indirectBufferRHI;
	}

	rhi::BufferHandle CullingStreams::getPreviousGPUCullingDrawCountBufferRHIHandle(uint32_t currentFrameIndex) const
	{
		const uint32_t frameCount = static_cast<uint32_t>(m_frames.m_perFrame.frameUserData.size());
		if (frameCount == 0 || currentFrameIndex >= frameCount || m_frames.m_perFrame.frameCounter <= 1) return {};
		const uint32_t previousFrameIndex = (currentFrameIndex + frameCount - 1u) % frameCount;
		return m_frames.m_perFrame.frameUserData[previousFrameIndex].visibility.drawCountBufferRHI;
	}

	rhi::BufferHandle CullingStreams::getPersistentIndirectStreamBufferRHIHandle(uint32_t frameIndex) const
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size()) return {};
		return m_frames.m_perFrame.frameUserData[frameIndex].persistentIndirectStreamBufferRHI;
	}

	rhi::BufferHandle CullingStreams::getPreviousPersistentIndirectStreamBufferRHIHandle(
		uint32_t currentFrameIndex) const
	{
		const uint32_t frameCount = static_cast<uint32_t>(m_frames.m_perFrame.frameUserData.size());
		if (frameCount == 0 || currentFrameIndex >= frameCount || m_frames.m_perFrame.frameCounter <= 1) return {};
		const uint32_t previousFrameIndex = (currentFrameIndex + frameCount - 1u) % frameCount;
		return m_frames.m_perFrame.frameUserData[previousFrameIndex].persistentIndirectStreamBufferRHI;
	}

	rhi::BufferHandle CullingStreams::getShadowCullingIndirectBufferRHIHandle(uint32_t frameIndex) const
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size()) return {};
		return m_frames.m_perFrame.frameUserData[frameIndex].shadowCullingIndirectBufferRHI;
	}

	uint32_t CullingStreams::getPreviousGPUCullingObjectCount(uint32_t currentFrameIndex,
	                                                        const GltfUploadResult* gltfModel) const
	{
		const uint32_t frameCount = static_cast<uint32_t>(m_frames.m_perFrame.frameUserData.size());
		if (frameCount == 0 || currentFrameIndex >= frameCount || m_frames.m_perFrame.frameCounter <= 1)
		{
			return 0;
		}

		const uint32_t previousFrameIndex = (currentFrameIndex + frameCount - 1u) % frameCount;
		const PerFrameResources::FrameUserData& previousFrame = m_frames.m_perFrame.frameUserData[previousFrameIndex];
		if (previousFrame.useExternalGPUCullingObjectBuffer)
		{
			return previousFrame.gpuCullingObjectCount;
		}
		if (gltfModel == nullptr)
		{
			return 0;
		}
		if (previousFrame.gpuCullingSourceModel != gltfModel)
		{
			return 0;
		}

		return previousFrame.gpuCullingObjectCount;
	}

	rhi::ArgumentTableHandle CullingStreams::getMDIDrawArgumentTable(uint32_t frameIndex) const
	{
		if (frameIndex < m_frames.m_perFrame.frameUserData.size())
		{
			return m_frames.m_perFrame.frameUserData[frameIndex].mdiDrawArgumentTable;
		}
		return {};
	}


	rhi::ArgumentTableHandle CullingStreams::getGBufferMDIDrawArgumentTable(uint32_t frameIndex) const
	{
		if (frameIndex < m_frames.m_perFrame.frameUserData.size())
		{
			return m_frames.m_perFrame.frameUserData[frameIndex].gbufferMdiDrawArgumentTable;
		}
		return {};
	}

	rhi::ArgumentTableHandle CullingStreams::getDepthMDIDrawArgumentTable(uint32_t frameIndex) const
	{
		if (frameIndex < m_frames.m_perFrame.frameUserData.size())
		{
			return m_frames.m_perFrame.frameUserData[frameIndex].depthMdiDrawArgumentTable;
		}
		return {};
	}

	rhi::ArgumentTableHandle CullingStreams::getCSMShadowMDIDrawArgumentTable(
		uint32_t frameIndex, uint32_t cascadeIndex) const
	{
		if (frameIndex < m_frames.m_perFrame.frameUserData.size() && cascadeIndex < shaderio::LCascadeCount)
		{
			return m_frames.m_perFrame.frameUserData[frameIndex].csmShadowMdiDrawArgumentTables[cascadeIndex];
		}
		return {};
	}

	void CullingStreams::uploadMDIDrawData(uint32_t frameIndex, std::span<const shaderio::DrawUniforms> drawData)
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size() || drawData.empty())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frameIndex];
		ensureMdiDrawDataBuffer(frameUserData, static_cast<uint32_t>(drawData.size()));
		if (frameUserData.mdiDrawDataBuffer.isNull())
		{
			return;
		}

		writeHostVisibleBuffer(m_runtime.device(), frameUserData.mdiDrawDataBuffer, drawData.data(),
		                       sizeof(shaderio::DrawUniforms) * drawData.size());
	}

	void CullingStreams::uploadMDIDrawDataRange(uint32_t frameIndex, uint32_t firstDrawIndex,
	                                          std::span<const shaderio::DrawUniforms> drawData)
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size() || drawData.empty())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frameIndex];
		ensureMdiDrawDataBuffer(frameUserData, firstDrawIndex + static_cast<uint32_t>(drawData.size()));
		if (frameUserData.mdiDrawDataBuffer.isNull())
		{
			return;
		}

		writeHostVisibleBufferRange(m_runtime.device(),
		                            frameUserData.mdiDrawDataBuffer,
		                            static_cast<uint64_t>(firstDrawIndex) * sizeof(shaderio::DrawUniforms),
		                            drawData.data(),
		                            sizeof(shaderio::DrawUniforms) * drawData.size());
	}

	void CullingStreams::uploadGBufferMDIDrawData(uint32_t frameIndex, std::span<const shaderio::DrawUniforms> drawData)
	{
		uploadGBufferMDIDrawDataRange(frameIndex, 0, drawData);
	}

	void CullingStreams::uploadGBufferMDIDrawDataRange(uint32_t frameIndex,
	                                                 uint32_t firstDrawIndex,
	                                                 std::span<const shaderio::DrawUniforms> drawData)
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size() || drawData.empty())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frameIndex];
		ensureGBufferMdiDrawDataBuffer(frameUserData, firstDrawIndex + static_cast<uint32_t>(drawData.size()));
		if (frameUserData.gbufferMdiDrawDataBuffer.isNull())
		{
			return;
		}

		const uint64_t offset = uint64_t(firstDrawIndex) * sizeof(GBufferRecord);
#ifdef MGIP_PACK_GBUFFER_DRAWS
		// Match the coherent mapped writes in FrameBufferWrites. Pack only the
		// dirty range and use the absolute draw index for the fragment lookup.
		auto* mapped = static_cast<std::byte*>(m_runtime.device().mapBuffer(frameUserData.gbufferMdiDrawDataBuffer));
		if (!mapped) return;
#ifdef MGIP_INLINE_GBUFFER_FACTORS
		writeGBufferDraws<true>(mapped + offset, firstDrawIndex, drawData);
#else
		writeGBufferDraws(mapped + offset, firstDrawIndex, drawData);
#endif
#else
		writeHostVisibleBufferRange(m_runtime.device(), frameUserData.gbufferMdiDrawDataBuffer,
		                            offset, drawData.data(), drawData.size_bytes());
#endif
	}

	void CullingStreams::uploadDepthMDIDrawData(uint32_t frameIndex, std::span<const shaderio::DrawUniforms> drawData)
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size() || drawData.empty())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frameIndex];
		ensureDepthMdiDrawDataBuffer(frameUserData, static_cast<uint32_t>(drawData.size()));
		if (frameUserData.depthMdiDrawDataBuffer.isNull())
		{
			return;
		}

		writeHostVisibleBuffer(m_runtime.device(), frameUserData.depthMdiDrawDataBuffer, drawData.data(),
		                       sizeof(shaderio::DrawUniforms) * drawData.size());
	}

	void CullingStreams::uploadDepthMDIDrawDataRange(uint32_t frameIndex,
	                                               uint32_t firstDrawIndex,
	                                               std::span<const shaderio::DrawUniforms> drawData)
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size() || drawData.empty())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frameIndex];
		ensureDepthMdiDrawDataBuffer(frameUserData, firstDrawIndex + static_cast<uint32_t>(drawData.size()));
		if (frameUserData.depthMdiDrawDataBuffer.isNull())
		{
			return;
		}

		writeHostVisibleBufferRange(m_runtime.device(),
		                            frameUserData.depthMdiDrawDataBuffer,
		                            static_cast<uint64_t>(firstDrawIndex) * sizeof(shaderio::DrawUniforms),
		                            drawData.data(),
		                            sizeof(shaderio::DrawUniforms) * drawData.size());
	}

	void CullingStreams::ensurePersistentIndirectStream(uint32_t frameIndex, uint32_t requiredDrawCount)
	{
		if (frameIndex >= m_frames.m_perFrame.frameUserData.size())
		{
			return;
		}

		PerFrameResources::FrameUserData& frameUserData = m_frames.m_perFrame.frameUserData[frameIndex];
		ensurePersistentIndirectStreamBuffer(frameUserData, requiredDrawCount);
	}

}
