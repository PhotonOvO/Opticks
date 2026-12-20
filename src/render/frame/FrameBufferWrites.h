#pragma once
#include "FrameSubmission.h"
#include "../view/ClipSpaceConvention.h"
#include <cstring>
namespace demo::frame_detail
{
	[[nodiscard]] constexpr clipspace::BackendConvention toClipSpaceBackend(rhi::BackendType backend)
		{
			switch (backend)
			{
			case rhi::BackendType::d3d12:
				return clipspace::BackendConvention::d3d12;
			case rhi::BackendType::metal:
				return clipspace::BackendConvention::metal;
			case rhi::BackendType::vulkan:
			default:
				return clipspace::BackendConvention::vulkan;
			}
		}
	inline void writeHostVisibleBuffer(rhi::Device& device, rhi::BufferHandle handle, const void* data,
	                                   const uint64_t size)
	{
		if (handle.isNull() || data == nullptr || size == 0)
		{
			return;
		}
		void* mapped = device.mapBuffer(handle);
		if (mapped == nullptr)
		{
			return;
		}
		std::memcpy(mapped, data, static_cast<size_t>(size));
		// cpuToGpu memory uses HOST_COHERENT; no flush required (matches VMA_MEMORY_USAGE_CPU_TO_GPU
		// path verified in TransientAllocator.cpp — persistent mapping, no flush).
	}

	inline void writeHostVisibleBufferRange(rhi::Device& device, rhi::BufferHandle handle,
	                                        const uint64_t offset,
	                                        const void* data,
	                                        const uint64_t size)
	{
		if (handle.isNull() || data == nullptr || size == 0)
		{
			return;
		}
		void* mapped = device.mapBuffer(handle);
		if (mapped == nullptr)
		{
			return;
		}
		std::byte* dst = static_cast<std::byte*>(mapped) + offset;
		std::memcpy(dst, data, static_cast<size_t>(size));
		// cpuToGpu memory uses HOST_COHERENT; no flush required.
	}
}
