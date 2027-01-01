#include "CullingPass.h"

#include "../../renderer/RenderTypes.h"
#include "../../draw/VisibilityFrame.h"
#include "../../../../shaders/shader_io.h"

#include <array>
#include <cstdio>
#include <cstdlib>

namespace demo
{
	PassNode::HandleSlice<PassResourceDependency> CullingPass::getDependencies() const
	{
		static const std::array<PassResourceDependency, 7> dependencies = {
			// hiz-depth-pyramid is a storage image written by compute, so Vulkan requires it to
			// stay in GENERAL for both the write and the sampled read.
			PassResourceDependency::texture(kPassDepthPyramidHandle, ResourceAccess::read, rhi::StageFlags::compute, rhi::HazardFlags::textureWrites,
			                                rhi::ResourceState::General).optional(),
			PassResourceDependency::buffer(kPassGPUCullObjectBufferHandle, ResourceAccess::read,
			                               rhi::StageFlags::compute, rhi::HazardFlags::bufferWrites).required(false),
			PassResourceDependency::buffer(kPassGPUCullDrawCountHandle, ResourceAccess::write,
				rhi::StageFlags::compute, rhi::HazardFlags::drawArguments | rhi::HazardFlags::bufferWrites).required(),
			PassResourceDependency::buffer(kPassGPUCullIndirectBufferHandle, ResourceAccess::write,
			                               rhi::StageFlags::compute, rhi::HazardFlags::drawArguments | rhi::HazardFlags::bufferWrites).required(),
			PassResourceDependency::buffer(kPassGPUCullStatsBufferHandle, ResourceAccess::write,
			                               rhi::StageFlags::compute, rhi::HazardFlags::bufferWrites).optional(),
			PassResourceDependency::buffer(kPassGPUCullUniformBufferHandle, ResourceAccess::read,
			                               rhi::StageFlags::compute, rhi::HazardFlags::bufferWrites).required(false),
			PassResourceDependency::buffer(kPassGPUCullResultBufferHandle, ResourceAccess::write,
			                               rhi::StageFlags::compute, rhi::HazardFlags::bufferWrites).optional(),
		};
#if defined(MGIP_NO_HIZ)
        // The frustum-only kernel has no depth-pyramid read.
        return {dependencies.data() + 1, static_cast<uint32_t>(dependencies.size() - 1)};
#else
		return {dependencies.data(), static_cast<uint32_t>(dependencies.size())};
#endif
	}

	bool CullingPass::shouldRecord(const PassContext& context) const
	{
		if (!context.commandBuffer || !context.params || !context.params->cameraUniforms || !m_visibility)
			return false;
		const auto* inputs = context.params->visibilityInputs;
		const bool external = inputs && inputs->usePersistentCullingObjects &&
			inputs->gpuCullObjectBuffer.isValid() && m_visibility->objectCount != 0;
		return (external || (context.params->meshCount != 0))
			&& !m_visibility->cullingPipeline.isNull() && !m_visibility->cullingArgumentTable.isNull()
			&& !m_visibility->indirectBuffer.isNull() && !m_visibility->drawCountBuffer.isNull();
	}

	void CullingPass::execute(const PassContext& context) const
	{
		if (context.commandBuffer == nullptr || context.params == nullptr || m_visibility == nullptr)
		{
			return;
		}

		rhi::CommandBuffer* cmdBuffer = context.commandBuffer;
		cmdBuffer->beginEvent("Culling");

		const PassFrameData& params = *context.params;
		// A301: the visibility module publishes its inputs once per frame.
		const VisibilityFrameData& visibility = *m_visibility;
		const uint32_t safeObjectCount = visibility.objectCount;
		static const bool traceCull = std::getenv("MGIP_CULL_TRACE") != nullptr;
		if (traceCull)
		{
			std::printf("[CullTrace] sceneView=%d persistent=%d objBuf=%d safeObjects=%u\n",
			            params.visibilityInputs != nullptr ? 1 : 0,
			            (params.visibilityInputs != nullptr && params.visibilityInputs->usePersistentCullingObjects) ? 1 : 0,
			            (params.visibilityInputs != nullptr && params.visibilityInputs->gpuCullObjectBuffer.isValid()) ? 1 : 0,
			            safeObjectCount);
			std::fflush(stdout);
		}
		const bool useExternalPersistentObjects = params.visibilityInputs != nullptr
			&& params.visibilityInputs->usePersistentCullingObjects
			&& params.visibilityInputs->gpuCullObjectBuffer.isValid()
			&& safeObjectCount > 0u;

		if (params.cameraUniforms != nullptr && !visibility.cullingPipeline.isNull())
		{
			const uint32_t objectCount =
				useExternalPersistentObjects
					? safeObjectCount
					: params.meshCount;
			const rhi::ArgumentTableHandle argumentTable = visibility.cullingArgumentTable;
			const rhi::BufferHandle indirectBuffer = visibility.indirectBuffer;
			const rhi::BufferHandle drawCountBuffer = visibility.drawCountBuffer;
			if (objectCount != 0u && !argumentTable.isNull() && !indirectBuffer.isNull() && !drawCountBuffer.isNull())
			{
				rhi::ComputeEncoder* enc = cmdBuffer->beginComputePass();
				enc->setPipeline(visibility.cullingPipeline);
				enc->setArgumentTable(0, argumentTable);
				enc->dispatch(rhi::DispatchDesc{
					.groupCountX = (objectCount + shaderio::LGPUCullingThreadCount - 1u) /
					shaderio::LGPUCullingThreadCount,
					.groupCountY = 1u,
					.groupCountZ = 1u
				});
				cmdBuffer->endEncoding();

				// Reorder only the compacted opaque stream. This consumes both the
				// count and commands written above and keeps a single indirect draw.
				if (!visibility.opaqueOrder.isNull())
				{
					cmdBuffer->barrier(rhi::StageFlags::compute, rhi::StageFlags::compute,
					                   rhi::HazardFlags::bufferWrites);
					enc = cmdBuffer->beginComputePass();
					enc->setPipeline(visibility.opaqueOrder);
					enc->setArgumentTable(0, argumentTable);
					enc->dispatch(rhi::DispatchDesc{.groupCountX = 1u, .groupCountY = 1u, .groupCountZ = 1u});
					cmdBuffer->endEncoding();
				}

				context.produced();

				// Culling writes category-compacted indirect args/counts. Opaque and alpha
				// consume them directly as command input; transparent draws may first read
				// them from the visibility-patch compute shader.
				cmdBuffer->barrier(rhi::StageFlags::compute,
#ifdef MGIP_OPAQUE_INSTANCING
				                   rhi::StageFlags::compute | rhi::StageFlags::commandInput | rhi::StageFlags::vertexShader,
#else
				                   rhi::StageFlags::compute | rhi::StageFlags::commandInput,
#endif
				                   rhi::HazardFlags::drawArguments | rhi::HazardFlags::bufferWrites);

				// Snapshot the culling outputs for CPU readback. The compute writes above are made
				// visible to transfer reads, then the device-local buffers are copied to gpuToCpu staging.
				// The stats/draw-count copies are unconditional (small). The result copy is always
				// recorded because the overlay may be enabled on any frame.
				const rhi::BufferHandle statsBuffer = visibility.statsBuffer;
				const rhi::BufferHandle statsStaging = visibility.statsStaging;
				const rhi::BufferHandle resultBuffer = visibility.resultBuffer;
				const rhi::BufferHandle resultStaging = visibility.resultStaging;
				const rhi::BufferHandle drawCountStaging = visibility.drawCountStaging;
				if (!statsBuffer.isNull() && !statsStaging.isNull() && !resultBuffer.isNull()
					&& !resultStaging.isNull() && !drawCountStaging.isNull())
				{
					const uint32_t resultCount = visibility.previousResultCount;
					cmdBuffer->barrier(rhi::StageFlags::compute, rhi::StageFlags::transfer,
					                   rhi::HazardFlags::bufferWrites);
					const std::array<rhi::BufferBarrier, 3> toTransferSrc{
						rhi::BufferBarrier{.buffer = statsBuffer, .before = rhi::ResourceState::ShaderWrite,
						                   .after = rhi::ResourceState::TransferSrc},
						rhi::BufferBarrier{.buffer = drawCountBuffer, .before = rhi::ResourceState::ShaderWrite,
						                   .after = rhi::ResourceState::TransferSrc},
						rhi::BufferBarrier{.buffer = resultBuffer, .before = rhi::ResourceState::ShaderWrite,
						                   .after = rhi::ResourceState::TransferSrc},
					};
					cmdBuffer->resourceBarrier({}, toTransferSrc);
					rhi::ComputeEncoder* copy = cmdBuffer->beginComputePass();
					copy->copyBuffer(statsBuffer, 0u, statsStaging, 0u, sizeof(shaderio::GPUCullStats));
					copy->copyBuffer(drawCountBuffer, 0u, drawCountStaging, 0u, sizeof(shaderio::GPUCullDrawCounts));
					if (resultCount != 0u)
					{
						copy->copyBuffer(resultBuffer, 0u, resultStaging, 0u, sizeof(uint32_t) * resultCount);
					}
					cmdBuffer->endEncoding();
					if (context.recordingStats)
						context.recordingStats->cullInputs = objectCount;
				}
			}
		}

		cmdBuffer->endEvent();
	}
} // namespace demo
