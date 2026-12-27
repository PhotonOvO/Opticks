#include "VisibilitySortPass.h"
#include "../../../../shaders/visibility_sort_limits.h"

#include "../../resources/ArgumentTables.h"
#include "../../resources/ShaderInterop.h"

#include <array>
#include <span>

namespace demo
{
	void recordVisibilitySort(const PassContext& context, const VisibilitySortDispatch& sort)
	{
		if (context.commandBuffer == nullptr || !sort.valid)
		{
			return;
		}

		if (sort.uploadKeyBufferHandle.isNull() || sort.uploadValueBufferHandle.isNull()
			|| sort.keyBufferHandle.isNull() || sort.valueBufferHandle.isNull())
		{
			return;
		}

		// Upload only the CPU-owned inputs: keys = GPUSceneObject index, values = draw index.
		// The keygen dispatch below writes every padded slot (distance key or 0xffffffff).
		const uint64_t copySize = static_cast<uint64_t>(sort.keygenPushConstants.activeCount) * sizeof(uint32_t);
		rhi::ComputeEncoder* copyEnc = context.commandBuffer->beginComputePass();
		copyEnc->copyBuffer(sort.uploadKeyBufferHandle, 0, sort.keyBufferHandle, 0, copySize);
		copyEnc->copyBuffer(sort.uploadValueBufferHandle, 0, sort.valueBufferHandle, 0, copySize);
		context.commandBuffer->endEncoding();

		// Same-pass barrier: copyBuffer uploads the keygen inputs, which the keygen compute
		// dispatch reads and overwrites in place.
		context.commandBuffer->barrier(rhi::StageFlags::transfer, rhi::StageFlags::compute,
		                               rhi::HazardFlags::bufferWrites);

		// GPU transparent sort-key generation: key = 0x80000000 | (asuint(d2) >> 2 & 0x3fffffff),
		// d2 = |GPUSceneObject translation - camera|^2; padding slots get 0xffffffff.
		{
			rhi::ComputeEncoder* keygenEnc = context.commandBuffer->beginComputePass();
			keygenEnc->setPipeline(sort.keygenPipelineHandle);
			keygenEnc->setArgumentTable(0, sort.keygenArgumentTable);
			keygenEnc->setRootConstants(kPrimaryRootConstantsSlot,
			                            std::as_bytes(std::span{&sort.keygenPushConstants, 1}));
			keygenEnc->dispatch(rhi::DispatchDesc{(sort.paddedElementCount + 63u) / 64u, 1u, 1u});
			context.commandBuffer->endEncoding();
		}

		// Same-pass barrier: keygen compute writes keys/values; the bitonic steps (or, for one
		// element, the visibility patch) read them from compute.
		context.commandBuffer->barrier(rhi::StageFlags::compute, rhi::StageFlags::compute,
		                               rhi::HazardFlags::bufferWrites);

		if (sort.paddedElementCount <= 1u)
		{
			context.produced();
			return;
		}

		const auto dispatchStep = [&](uint32_t level, uint32_t levelMask, uint32_t groups)
		{
			const shaderio::BitonicSortPushConstants pushConstants{
				.elementCount = sort.paddedElementCount,
				.level = level,
				.levelMask = levelMask,
				.descending = 1u,
			};
			rhi::ComputeEncoder* enc = context.commandBuffer->beginComputePass();
			enc->setPipeline(sort.pipelineHandle);
			enc->setArgumentTable(0, sort.argumentTable);
			enc->setRootConstants(kPrimaryRootConstantsSlot, std::as_bytes(std::span{&pushConstants, 1}));
			enc->dispatch(rhi::DispatchDesc{groups, 1u, 1u});
			context.commandBuffer->endEncoding();
			// Same-pass barrier: each bitonic step reads the key/value data written
			// by the previous dispatch; PassExecutor cannot model sub-dispatch phases.
			context.commandBuffer->barrier(rhi::StageFlags::compute, rhi::StageFlags::compute,
			                               rhi::HazardFlags::bufferWrites);
		};
#ifdef HMOBILE_APPLE_TILE
		if (sort.paddedElementCount <= HMOBILE_LOCAL_SORT_CAPACITY)
		{
			dispatchStep(0u, 0u, 1u);
			context.produced();
			return;
		}
#endif
		for (uint32_t level = 2u; level <= sort.paddedElementCount; level <<= 1u)
		{
			for (uint32_t levelMask = level >> 1u; levelMask > 0u; levelMask >>= 1u)
				dispatchStep(level, levelMask, (sort.paddedElementCount + 63u) / 64u);
		}
		context.produced();
	}

	VisibilitySortPass::VisibilitySortPass(Bindings bindings)
		: m_bindings(bindings)
	{
	}

	PassNode::HandleSlice<PassResourceDependency> VisibilitySortPass::getDependencies() const
	{
		static const std::array<PassResourceDependency, 2> dependencies = {
			PassResourceDependency::buffer(kPassSortKeyBufferHandle, ResourceAccess::readWrite,
			                               rhi::StageFlags::transfer | rhi::StageFlags::compute, rhi::HazardFlags::bufferWrites).required(false),
			PassResourceDependency::buffer(kPassSortValueBufferHandle, ResourceAccess::readWrite,
			                               rhi::StageFlags::transfer | rhi::StageFlags::compute, rhi::HazardFlags::bufferWrites).required(false),
		};
		return {dependencies.data(), static_cast<uint32_t>(dependencies.size())};
	}

	void VisibilitySortPass::execute(const PassContext& context) const
	{
		if (context.commandBuffer == nullptr)
		{
			return;
		}

		context.commandBuffer->beginEvent("VisibilitySort");
		recordVisibilitySort(context, m_bindings);
		context.commandBuffer->endEvent();
	}
} // namespace demo
