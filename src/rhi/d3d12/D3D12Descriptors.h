#pragma once

#include <d3d12.h>
#if defined(__MINGW32__) && !defined(_MSC_VER)
#include "_autogen/D3D12AgilityIIDs.h"
#endif

// The Agility SDK declares COM methods returning a struct by value on MSVC
// and with an explicit first result parameter on other Windows ABIs. Keep
// the compiler's own interface declarations and vtable layout on each.
namespace demo::rhi::d3d12::descriptors {

inline D3D12_RESOURCE_DESC resource(ID3D12Resource* object) noexcept
{
#if defined(_MSC_VER) || !defined(_WIN32)
  return object->GetDesc();
#else
  D3D12_RESOURCE_DESC result{};
  object->GetDesc(&result);
  return result;
#endif
}

inline D3D12_CPU_DESCRIPTOR_HANDLE cpuStart(ID3D12DescriptorHeap* heap) noexcept
{
#if defined(_MSC_VER) || !defined(_WIN32)
  return heap->GetCPUDescriptorHandleForHeapStart();
#else
  D3D12_CPU_DESCRIPTOR_HANDLE result{};
  heap->GetCPUDescriptorHandleForHeapStart(&result);
  return result;
#endif
}

inline D3D12_GPU_DESCRIPTOR_HANDLE gpuStart(ID3D12DescriptorHeap* heap) noexcept
{
#if defined(_MSC_VER) || !defined(_WIN32)
  return heap->GetGPUDescriptorHandleForHeapStart();
#else
  D3D12_GPU_DESCRIPTOR_HANDLE result{};
  heap->GetGPUDescriptorHandleForHeapStart(&result);
  return result;
#endif
}

inline UINT64 allocationSize(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc) noexcept
{
#if defined(_MSC_VER) || !defined(_WIN32)
  return device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
#else
  D3D12_RESOURCE_ALLOCATION_INFO result{};
  device->GetResourceAllocationInfo(&result, 0, 1, &desc);
  return result.SizeInBytes;
#endif
}

} // namespace demo::rhi::d3d12::descriptors
