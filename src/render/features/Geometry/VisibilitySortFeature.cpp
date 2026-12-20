#include "../../frame/FrameSubmission.h"
#include "../../frame/FrameTuning.h"
#include "../../resources/UploadUtils.h"
#include "../../../core/ProfilerMarkers.h"
#include <cstring>
#include "VisibilitySortFeature.h"
#include "../../resources/ShaderInterop.h"
#include "../../resources/EmbeddedShaderLibrary.h"
#include "../../../rhi/RHIPipeline.h"
#include "_autogen/shader.bitonic_sort.slang.h"
#include "_autogen/shader.transparent_visibility_patch.slang.h"
#include "_autogen/shader.visibility_sort_keygen.slang.h"

namespace demo
{
	void VisibilitySortFeature::initVisibilitySortResources(rhi::Device& device, uint32_t frameCount)
	{
		shutdownVisibilitySortResources(device);


		// 2 storage buffers (key + value), compute. RHI ArgumentLayout + per-frame owned tables.
		const std::array<ArgumentLayoutEntry, 2> sortEntries{
			{
				{0, rhi::ShaderStage::compute, rhi::BindlessResourceType::storageBuffer, 1},
				{1, rhi::ShaderStage::compute, rhi::BindlessResourceType::storageBuffer, 1},
			}
		};
		m_visibilitySortArgumentLayout = m_sortBindings.layout(device,
			ArgumentLayoutDesc{.entries = sortEntries.data(), .entryCount = static_cast<uint32_t>(sortEntries.size())});

#ifdef USE_SLANG
		const std::array<rhi::ArgumentLayoutHandle, 1> argumentLayouts{{m_visibilitySortArgumentLayout}};
		const std::array<rhi::RootBindingDesc, 1> rootBindings{{
			rhi::RootBindingDesc{
				.slot = kPrimaryRootConstantsSlot,
				.kind = rhi::RootBindingKind::constants,
				.visibility = rhi::ShaderStage::compute,
				.size = sizeof(shaderio::BitonicSortPushConstants),
				.alignment = alignof(shaderio::BitonicSortPushConstants),
			},
		}};
		const rhi::PipelineBindingSchemaStorage bindingSchema{argumentLayouts, rootBindings};
		const rhi::ComputePipelineDesc desc{
			.shaderStage =
			rhi::ShaderEntry{
				.stage = rhi::ShaderStage::compute,
				.library = loadEmbeddedSpirvLibrary(
					device, shader_bitonic_sort_slang, "bitonic-sort"),
				.entryPoint = "bitonicSortMain",
				},
				.bindingSchema = bindingSchema.view(),
				.threadgroupSize = {64, 1, 1},
				.specializationVariant = 0x6401u,
			};
		m_visibilitySortPipelineHandle = device.createComputePipeline(desc);
#endif

		// Transparent key generation: sortKeys/sortValues (read-write) + GPUSceneObject (read).
		const std::array<ArgumentLayoutEntry, 3> keygenEntries{
			{
				{0, rhi::ShaderStage::compute, rhi::BindlessResourceType::storageBuffer, 1},
				{1, rhi::ShaderStage::compute, rhi::BindlessResourceType::storageBuffer, 1},
				{2, rhi::ShaderStage::compute, rhi::BindlessResourceType::storageBuffer, 1},
			}
		};
		m_visibilitySortKeygenArgumentLayout = m_sortBindings.layout(device,
			ArgumentLayoutDesc{
				.entries = keygenEntries.data(), .entryCount = static_cast<uint32_t>(keygenEntries.size())
			});

#ifdef USE_SLANG
		{
			const std::array<rhi::ArgumentLayoutHandle, 1> keygenArgumentLayouts{
				{m_visibilitySortKeygenArgumentLayout}
			};
			const std::array<rhi::RootBindingDesc, 1> keygenRootBindings{{
				rhi::RootBindingDesc{
					.slot = kPrimaryRootConstantsSlot,
					.kind = rhi::RootBindingKind::constants,
					.visibility = rhi::ShaderStage::compute,
					.size = sizeof(VisibilitySortKeygenPushConstants),
					.alignment = alignof(VisibilitySortKeygenPushConstants),
				},
			}};
			const rhi::PipelineBindingSchemaStorage keygenBindingSchema{keygenArgumentLayouts, keygenRootBindings};
			const rhi::ComputePipelineDesc keygenDesc{
				.shaderStage =
				rhi::ShaderEntry{
					.stage = rhi::ShaderStage::compute,
					.library = loadEmbeddedSpirvLibrary(
						device, shader_visibility_sort_keygen_slang, "visibility-sort-keygen"),
					.entryPoint = "visibilitySortKeygenMain",
				},
				.bindingSchema = keygenBindingSchema.view(),
				.threadgroupSize = {64, 1, 1},
				.specializationVariant = 0x6402u,
			};
			m_visibilitySortKeygenPipelineHandle = device.createComputePipeline(keygenDesc);
		}
#endif

		m_visibilitySortFrames.resize(frameCount);

		for (uint32_t frameIndex = 0; frameIndex < frameCount; ++frameIndex)
		{
			m_visibilitySortFrames[frameIndex].argumentTable =
				m_sortBindings.persistent(device, m_visibilitySortArgumentLayout, "gpu-driven-visibility-sort");
			m_visibilitySortFrames[frameIndex].keygenArgumentTable =
				m_sortBindings.persistent(device, m_visibilitySortKeygenArgumentLayout,
				                                         "gpu-driven-visibility-sort-keygen");
		}
		if (m_visibilitySortPass) m_visibilitySortPass->setBindings({});
	}

	void VisibilitySortFeature::shutdownVisibilitySortResources(rhi::Device& device)
	{
		for (VisibilitySortFrameResources& frameResources : m_visibilitySortFrames)
		{
			if (!frameResources.uploadKeyBuffer.isNull())
				device.destroyBuffer(frameResources.uploadKeyBuffer);
			if (!frameResources.uploadValueBuffer.isNull())
				device.destroyBuffer(frameResources.uploadValueBuffer);
			if (!frameResources.keyBuffer.isNull()) device.destroyBuffer(frameResources.keyBuffer);
			if (!frameResources.valueBuffer.isNull()) device.destroyBuffer(frameResources.valueBuffer);
			frameResources = {};
		}
		m_visibilitySortFrames.clear();

		device.destroyPipeline(m_visibilitySortPipelineHandle);
		m_visibilitySortPipelineHandle = {};
		m_visibilitySortArgumentLayout = {};
		device.destroyPipeline(m_visibilitySortKeygenPipelineHandle);
		m_visibilitySortKeygenPipelineHandle = {};
		m_sortBindings.shutdown(device);
		m_visibilitySortKeygenArgumentLayout = {};
		if (m_visibilitySortPass) m_visibilitySortPass->setBindings({});
	}

	void VisibilitySortFeature::initTransparentVisibilityPatchResources(rhi::Device& device, uint32_t frameCount)
	{
		shutdownTransparentVisibilityPatchResources(device);

		const std::array<ArgumentLayoutEntry, 6> patchEntries{
			{
				{0, rhi::ShaderStage::compute, rhi::BindlessResourceType::storageBuffer, 1},
				{1, rhi::ShaderStage::compute, rhi::BindlessResourceType::storageBuffer, 1},
				{2, rhi::ShaderStage::compute, rhi::BindlessResourceType::storageBuffer, 1},
				{3, rhi::ShaderStage::compute, rhi::BindlessResourceType::storageBuffer, 1},
				{4, rhi::ShaderStage::compute, rhi::BindlessResourceType::storageBuffer, 1},
				{5, rhi::ShaderStage::compute, rhi::BindlessResourceType::storageBuffer, 1},
			}
		};
		m_transparentVisibilityPatchArgumentLayout = m_patchBindings.layout(device,
			ArgumentLayoutDesc{
				.entries = patchEntries.data(), .entryCount = static_cast<uint32_t>(patchEntries.size())
			});

#ifdef USE_SLANG
		const std::array<rhi::ArgumentLayoutHandle, 1> argumentLayouts{{m_transparentVisibilityPatchArgumentLayout}};
		const std::array<rhi::RootBindingDesc, 1> rootBindings{{
			rhi::RootBindingDesc{
				.slot = kPrimaryRootConstantsSlot,
				.kind = rhi::RootBindingKind::constants,
				.visibility = rhi::ShaderStage::compute,
				.size = sizeof(shaderio::TransparentVisibilityPatchPushConstants),
				.alignment = alignof(shaderio::TransparentVisibilityPatchPushConstants),
			},
		}};
		const rhi::PipelineBindingSchemaStorage bindingSchema{argumentLayouts, rootBindings};
		const rhi::ComputePipelineDesc desc{
			.shaderStage =
			rhi::ShaderEntry{
				.stage = rhi::ShaderStage::compute,
				.library = loadEmbeddedSpirvLibrary(
					device, shader_transparent_visibility_patch_slang,
					"transparent-visibility-patch"),
				.entryPoint = "transparentVisibilityPatchMain",
				},
				.bindingSchema = bindingSchema.view(),
				.threadgroupSize = {64, 1, 1},
				.specializationVariant = 0x7001u,
			};
		m_transparentVisibilityPatchPipelineHandle = device.createComputePipeline(desc);
#endif

		m_transparentVisibilityPatchFrames.resize(frameCount);
		for (uint32_t frameIndex = 0; frameIndex < frameCount; ++frameIndex)
		{
			m_transparentVisibilityPatchFrames[frameIndex].argumentTables[0] =
				m_patchBindings.persistent(device, m_transparentVisibilityPatchArgumentLayout,
				                                         "transparent-visibility-patch-gbuffer");
			m_transparentVisibilityPatchFrames[frameIndex].argumentTables[1] =
				m_patchBindings.persistent(device, m_transparentVisibilityPatchArgumentLayout,
				                                         "transparent-visibility-patch-forward");
		}
	}

	void VisibilitySortFeature::shutdownTransparentVisibilityPatchResources(rhi::Device& device)
	{
		for (TransparentVisibilityFrameResources& frameResources : m_transparentVisibilityPatchFrames)
		{
			if (!frameResources.prefixBuffers[0].isNull())
				device.destroyBuffer(frameResources.prefixBuffers[0]);
			if (!frameResources.prefixBuffers[1].isNull())
				device.destroyBuffer(frameResources.prefixBuffers[1]);
			frameResources = {};
		}
		m_transparentVisibilityPatchFrames.clear();

		device.destroyPipeline(m_transparentVisibilityPatchPipelineHandle);
		m_transparentVisibilityPatchPipelineHandle = {};
		m_patchBindings.shutdown(device);

		m_transparentVisibilityPatchArgumentLayout = {};
	}
	void VisibilitySortFeature::ensureVisibilitySortCapacity(VisibilitySortInputs renderer, uint32_t frameIndex, uint32_t requiredCount)
	{
		if (frameIndex >= m_visibilitySortFrames.size())
		{
			return;
		}

		VisibilitySortFeature::VisibilitySortFrameResources& frameResources = m_visibilitySortFrames[frameIndex];
		VisibilitySortFeature::TransparentVisibilityFrameResources* patchFrameResources = frameIndex < m_transparentVisibilityPatchFrames.
		                                                           size()
			                                                           ? &m_transparentVisibilityPatchFrames[frameIndex]
			                                                           : nullptr;
		const bool growSortBuffers = frameResources.capacity < requiredCount;
		const bool growPatchBuffers = patchFrameResources != nullptr && patchFrameResources->prefixCapacity <
			requiredCount;
		if (!growSortBuffers && !growPatchBuffers)
		{
			return;
		}

		// The sole caller runs in the authoritative frame-slot callback. These buffers
		// and their ArgumentTables belong only to frameIndex, whose timeline value has
		// already retired, so replacement does not require a queue/device idle.

		const uint64_t bufferSize = static_cast<uint64_t>(requiredCount) * sizeof(uint32_t);
		if (growSortBuffers)
		{
			rhi::Device& device = renderer.submission.getRHIDevice();
			if (!frameResources.uploadKeyBuffer.isNull()) device.destroyBuffer(frameResources.uploadKeyBuffer);
			if (!frameResources.uploadValueBuffer.isNull()) device.destroyBuffer(frameResources.uploadValueBuffer);
			if (!frameResources.keyBuffer.isNull()) device.destroyBuffer(frameResources.keyBuffer);
			if (!frameResources.valueBuffer.isNull()) device.destroyBuffer(frameResources.valueBuffer);

			frameResources.uploadKeyBuffer = upload::createMappedUploadStagingBuffer(device, bufferSize);
			frameResources.uploadValueBuffer = upload::createMappedUploadStagingBuffer(device, bufferSize);
			frameResources.uploadKeyMapped = device.mapBuffer(frameResources.uploadKeyBuffer);
			frameResources.uploadValueMapped = device.mapBuffer(frameResources.uploadValueBuffer);
			frameResources.keyBuffer = device.createBuffer(rhi::BufferDesc{
				.size = bufferSize,
				.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::transferSrc
					| rhi::BufferUsageFlags::transferDst,
				.memoryUsage = rhi::MemoryUsage::gpuOnly,
				.debugName = "VisibilitySort.keys",
			});
			frameResources.valueBuffer = device.createBuffer(rhi::BufferDesc{
				.size = bufferSize,
				.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::transferSrc
					| rhi::BufferUsageFlags::transferDst,
				.memoryUsage = rhi::MemoryUsage::gpuOnly,
				.debugName = "VisibilitySort.values",
			});
			frameResources.capacity = requiredCount;
			updateVisibilitySortArgumentTable(renderer, frameIndex);
		}

		if (growPatchBuffers)
		{
			rhi::Device& device = renderer.submission.getRHIDevice();
			if (!patchFrameResources->prefixBuffers[0].isNull())
				device.destroyBuffer(patchFrameResources->prefixBuffers[0]);
			if (!patchFrameResources->prefixBuffers[1].isNull())
				device.destroyBuffer(patchFrameResources->prefixBuffers[1]);
			patchFrameResources->prefixBuffers[0] = device.createBuffer(rhi::BufferDesc{
				.size = bufferSize,
				.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::transferSrc
					| rhi::BufferUsageFlags::transferDst,
				.memoryUsage = rhi::MemoryUsage::gpuOnly,
				.debugName = "TransparentVisibilityPatch.prefixA",
			});
			patchFrameResources->prefixBuffers[1] = device.createBuffer(rhi::BufferDesc{
				.size = bufferSize,
				.usage = rhi::BufferUsageFlags::storage | rhi::BufferUsageFlags::transferSrc
					| rhi::BufferUsageFlags::transferDst,
				.memoryUsage = rhi::MemoryUsage::gpuOnly,
				.debugName = "TransparentVisibilityPatch.prefixB",
			});
			patchFrameResources->prefixCapacity = requiredCount;
			patchFrameResources->boundPrefixAHandles = {};
			patchFrameResources->boundPrefixBHandles = {};
		}
	}

	void VisibilitySortFeature::updateVisibilitySortArgumentTable(VisibilitySortInputs renderer, uint32_t frameIndex)
	{
		if (frameIndex >= m_visibilitySortFrames.size())
		{
			return;
		}

		VisibilitySortFeature::VisibilitySortFrameResources& frameResources = m_visibilitySortFrames[frameIndex];
		if (frameResources.argumentTable.isNull()
			|| frameResources.keyBuffer.isNull() || frameResources.valueBuffer.isNull())
		{
			return;
		}

		// key/value buffers are owned RHI handles recreated on capacity growth; rewrite the
		// ArgumentTable so it resolves the current buffers.
		const std::array<rhi::ArgumentWrite, 2> writes{
			{
				rhi::ArgumentWrite{
					.binding = 0, .type = rhi::ArgumentType::storageBuffer, .buffer = frameResources.keyBuffer
				},
				rhi::ArgumentWrite{
					.binding = 1, .type = rhi::ArgumentType::storageBuffer, .buffer = frameResources.valueBuffer
				},
			}
		};
		renderer.state.updateArgumentTable(frameResources.argumentTable, writes.data(),
		                               static_cast<uint32_t>(writes.size()));
	}

	void VisibilitySortFeature::updateVisibilitySortKeygenArgumentTable(VisibilitySortInputs renderer, uint32_t frameIndex,
	                                                                rhi::BufferHandle sceneObjectBuffer)
	{
		if (frameIndex >= m_visibilitySortFrames.size())
		{
			return;
		}

		VisibilitySortFeature::VisibilitySortFrameResources& frameResources = m_visibilitySortFrames[frameIndex];
		if (frameResources.keygenArgumentTable.isNull() || frameResources.keyBuffer.isNull()
			|| frameResources.valueBuffer.isNull() || sceneObjectBuffer.isNull())
		{
			frameResources.boundKeygenSceneObjectBuffer = {};
			return;
		}

		if (frameResources.boundKeygenKeyBuffer == frameResources.keyBuffer
			&& frameResources.boundKeygenValueBuffer == frameResources.valueBuffer
			&& frameResources.boundKeygenSceneObjectBuffer == sceneObjectBuffer)
		{
			return;
		}

		// Called only from the authoritative frame-slot callback: this table is used solely
		// by frameIndex, whose previous submission has retired, so rewriting it is safe.
		const std::array<rhi::ArgumentWrite, 3> writes{
			{
				rhi::ArgumentWrite{
					.binding = 0, .type = rhi::ArgumentType::storageBuffer, .buffer = frameResources.keyBuffer,
					.accessIntent = rhi::ArgumentAccessIntent::readWrite
				},
				rhi::ArgumentWrite{
					.binding = 1, .type = rhi::ArgumentType::storageBuffer, .buffer = frameResources.valueBuffer,
					.accessIntent = rhi::ArgumentAccessIntent::readWrite
				},
				rhi::ArgumentWrite{
					.binding = 2, .type = rhi::ArgumentType::storageBuffer, .buffer = sceneObjectBuffer
				},
			}
		};
		renderer.state.updateArgumentTable(frameResources.keygenArgumentTable, writes.data(),
		                               static_cast<uint32_t>(writes.size()));
		frameResources.boundKeygenKeyBuffer = frameResources.keyBuffer;
		frameResources.boundKeygenValueBuffer = frameResources.valueBuffer;
		frameResources.boundKeygenSceneObjectBuffer = sceneObjectBuffer;
	}

	void VisibilitySortFeature::prepareVisibilitySortInputs(VisibilitySortInputs renderer, uint32_t frameIndex, uint32_t sceneObjectCount, rhi::BufferHandle sceneObjectBuffer)
	{
		VKDEMO_CPU_SCOPE("Renderer.PrepareVisibilitySort");
		if (frameIndex >= m_visibilitySortFrames.size())
		{
			return;
		}

		VisibilitySortFeature::VisibilitySortFrameResources& frameResources = m_visibilitySortFrames[frameIndex];
		if (m_visibilitySortInputObjects.empty()
			|| m_visibilitySortInputSceneObjects.size() != m_visibilitySortInputObjects.size())
		{
			frameResources.activeElementCount = 0;
			frameResources.paddedElementCount = 0;
			return;
		}

		const uint32_t paddedCount = frame_detail::nextPowerOfTwo(static_cast<uint32_t>(m_visibilitySortInputObjects.size()));
		ensureVisibilitySortCapacity(renderer, frameIndex, paddedCount);
		if (frameResources.uploadKeyMapped == nullptr || frameResources.uploadValueMapped == nullptr)
		{
			frameResources.activeElementCount = 0;
			frameResources.paddedElementCount = 0;
			return;
		}

		// This runs in the authoritative frame-slot callback after refreshSceneView, so the
		// scene object buffer is the one the culling pass reads this frame. The keygen table
		// belongs only to frameIndex, whose previous GPU use has retired.
		updateVisibilitySortKeygenArgumentTable(renderer, frameIndex, sceneObjectBuffer);
		if (frameResources.boundKeygenSceneObjectBuffer.isNull())
		{
			frameResources.activeElementCount = 0;
			frameResources.paddedElementCount = 0;
			return;
		}

		// GPU key generation input: keys carry the GPUSceneObject index of each transparent
		// draw, values carry the draw index. shader.visibility_sort_keygen.slang replaces the
		// keys with distance keys and writes the 0xffffffff padding slots itself.
		auto* mappedKeys = static_cast<uint32_t*>(frameResources.uploadKeyMapped);
		auto* mappedValues = static_cast<uint32_t*>(frameResources.uploadValueMapped);
		const uint32_t activeCount = static_cast<uint32_t>(m_visibilitySortInputObjects.size());
		std::memcpy(mappedKeys, m_visibilitySortInputSceneObjects.data(), activeCount * sizeof(uint32_t));
		std::memcpy(mappedValues, m_visibilitySortInputObjects.data(), activeCount * sizeof(uint32_t));
		frameResources.keygenCameraPosition = m_visibilitySortCameraPosition;
		frameResources.keygenSceneObjectCount = sceneObjectCount;
		frameResources.activeElementCount = activeCount;
		frameResources.paddedElementCount = paddedCount;
	}

}
