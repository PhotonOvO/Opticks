#include "D3D12CommandBuffer.h"
#include "D3D12Device.h"

#define NOMINMAX
#include <Windows.h>
#include <cstring>
#include "D3D12Descriptors.h"
#include <stdexcept>
#include <wrl/client.h>

namespace demo::rhi::d3d12
{
namespace
{
using Microsoft::WRL::ComPtr;
using Flags = AccelerationStructureBuildFlags;
constexpr auto alignment = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;

void check(bool ok, const char *reason)
{
    if (!ok)
        throw std::runtime_error(reason);
}

uint64_t address(const D3D12Device &device, BufferHandle buffer, uint64_t offset, uint64_t bytes)
{
    const auto size = device.resolveBufferSize(buffer);
    check(bytes && offset <= size && bytes <= size - offset, "DXR buffer range out of bounds");
    return static_cast<ID3D12Resource *>(device.resolveBuffer(buffer))->GetGPUVirtualAddress() + offset;
}

struct Inputs
{
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometry;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS native{};

    Inputs(const D3D12Device &device, const AccelerationStructureBuildDesc &desc)
    {
        const auto f = desc.buildFlags;
        check(!any(f & Flags::allowCompaction), "DXR compaction not enabled");
        check(!any(f & Flags::preferFastTrace) || !any(f & Flags::preferFastBuild), "Conflicting DXR build flags");
        if (any(f & Flags::allowUpdate))
            native.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
        if (any(f & Flags::preferFastBuild))
            native.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
        if (any(f & Flags::preferFastTrace))
            native.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        native.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        if (desc.type == AccelerationStructureType::topLevel)
        {
            native.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
            native.NumDescs = desc.instanceCount;
            check(desc.geometries.empty() && desc.instanceCount <= (1u << 24) &&
                      desc.instanceBufferOffset % D3D12_RAYTRACING_INSTANCE_DESCS_BYTE_ALIGNMENT == 0,
                  "Invalid DXR instances");
            native.InstanceDescs = address(device, desc.instanceBuffer, desc.instanceBufferOffset,
                                           sizeof(D3D12_RAYTRACING_INSTANCE_DESC) * desc.instanceCount);
            return;
        }
        check(!desc.geometries.empty() && desc.geometries.size() <= (1u << 24), "Invalid DXR geometry count");
        native.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        geometry.reserve(desc.geometries.size());
        for (const auto &g : desc.geometries)
        {
            check(g.vertexCount && g.vertexStride >= 12 && !(g.vertexStride % 4) && !(g.vertexOffset % 4),
                  "Invalid DXR vertex layout");
            auto &item = geometry.emplace_back();
            item.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
            if (any(g.flags & RTGeometryFlags::opaque))
                item.Flags |= D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
            if (any(g.flags & RTGeometryFlags::noDuplicateAnyHitInvocation))
                item.Flags |= D3D12_RAYTRACING_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION;
            auto &t = item.Triangles;
            t.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
            t.VertexCount = g.vertexCount;
            t.VertexBuffer.StrideInBytes = g.vertexStride;
            t.VertexBuffer.StartAddress =
                address(device, g.vertexBuffer, g.vertexOffset, uint64_t(g.vertexCount - 1) * g.vertexStride + 12);
            if (g.indexCount)
            {
                const uint64_t width = g.indexFormat == IndexFormat::uint16 ? 2 : 4;
                check(!(g.indexCount % 3) && !(g.indexOffset % width), "Invalid DXR index range");
                t.IndexCount = g.indexCount;
                t.IndexFormat = width == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
                t.IndexBuffer = address(device, g.indexBuffer, g.indexOffset, width * g.indexCount);
            }
            else
                check(!(g.vertexCount % 3), "Incomplete DXR triangle");
        }
        native.NumDescs = static_cast<UINT>(geometry.size());
        native.pGeometryDescs = geometry.data();
    }
};
} // namespace

AccelerationStructureSizes D3D12Device::queryAccelerationStructureSizes(
    const AccelerationStructureBuildDesc &desc) const
{
    if (!m_capabilities.rayQueryInCompute)
        return {};
    Inputs inputs(*this, desc);
    ComPtr<ID3D12Device5> device;
    check(SUCCEEDED(static_cast<ID3D12Device *>(m_d3d12Device)->QueryInterface(IID_PPV_ARGS(&device))),
          "DXR requires Device5");
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs.native, &info);
    check(info.ResultDataMaxSizeInBytes != 0, "DXR rejected prebuild inputs");
    return {info.ResultDataMaxSizeInBytes, info.ScratchDataSizeInBytes, info.UpdateScratchDataSizeInBytes};
}

AccelerationStructureHandle D3D12Device::createAccelerationStructure(const AccelerationStructureDesc &desc)
{
    if (!m_capabilities.rayQueryInCompute)
        return {};
    check(desc.sizeBytes && desc.sizeBytes <= UINT64_MAX - alignment && m_nextBufferIndex, "Invalid DXR allocation");
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = (desc.sizeBytes + alignment - 1) & ~uint64_t(alignment - 1);
    d.Height = d.DepthOrArraySize = d.MipLevels = d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    constexpr auto state = D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;
    ComPtr<ID3D12Resource> resource;
    check(SUCCEEDED(
              static_cast<ID3D12Device *>(m_d3d12Device)
                  ->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&resource))),
          "DXR allocation failed");
    // Internal buffer records reuse submission tracking and deferred destruction.
    const BufferHandle storage{m_nextBufferIndex++, m_handleGeneration};
    m_structures.emplace(storage.index, ASRecord{desc.type, storage});
    try
    {
        m_buffers.emplace(storage.index,
                          BufferRecord{.resource = resource.Get(), .size = d.Width, .nativeState = state});
    }
    catch (...)
    {
        m_structures.erase(storage.index);
        throw;
    }
    if (m_allocationObserver)
        m_allocationObserver->allocated(resource.Get(),
            desc.type == AccelerationStructureType::bottomLevel ? AllocationObserver::Kind::bottom : AllocationObserver::Kind::top,
            desc.debugName, desc.sizeBytes,
            descriptors::allocationSize(static_cast<ID3D12Device *>(m_d3d12Device), d));
    resource.Detach();
    return {storage.index, storage.generation};
}

const D3D12Device::ASRecord &D3D12Device::structure(AccelerationStructureHandle h) const
{
    check(h.generation == m_handleGeneration && m_structures.contains(h.index), "Stale DXR structure");
    return m_structures.at(h.index);
}

void D3D12Device::destroyAccelerationStructure(AccelerationStructureHandle h)
{
    if (h.isNull())
        return;
    destroyBuffer(structure(h).storage);
    m_structures.erase(h.index);
}

uint64_t D3D12Device::getAccelerationStructureGpuId(AccelerationStructureHandle h) const
{
    return address(*this, structure(h).storage, 0, 1);
}

uint32_t D3D12Device::getRTInstanceStride() const
{
    return m_capabilities.rayQueryInCompute ? sizeof(D3D12_RAYTRACING_INSTANCE_DESC) : 0;
}

bool D3D12Device::writeRTInstances(std::span<const RTInstanceDesc> src, std::span<std::byte> dst) const
{
    if (!m_capabilities.rayQueryInCompute || src.size() > dst.size() / sizeof(D3D12_RAYTRACING_INSTANCE_DESC))
        return false;
    for (const auto &instance : src)
    {
        if (instance.instanceCustomIndex > 0xffffff || instance.blas.generation != m_handleGeneration ||
            !m_structures.contains(instance.blas.index) ||
            structure(instance.blas).type != AccelerationStructureType::bottomLevel)
            return false;
        D3D12_RAYTRACING_INSTANCE_DESC d{};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                d.Transform[r][c] = instance.transform[c * 4 + r];
        d.InstanceID = instance.instanceCustomIndex;
        d.InstanceMask = instance.mask;
        const auto f = instance.flags;
        if (any(f & RTInstanceFlags::forceOpaque) && any(f & RTInstanceFlags::forceNonOpaque))
            return false;
        if (any(f & RTInstanceFlags::triangleCullDisable))
            d.Flags |= D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE;
        if (any(f & RTInstanceFlags::triangleFrontCounterClockwise))
            d.Flags |= D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE;
        if (any(f & RTInstanceFlags::forceOpaque))
            d.Flags |= D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE;
        if (any(f & RTInstanceFlags::forceNonOpaque))
            d.Flags |= D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE;
        d.AccelerationStructure = getAccelerationStructureGpuId(instance.blas);
        std::memcpy(dst.data(), &d, sizeof(d));
        dst = dst.subspan(sizeof(d));
    }
    return true;
}

void D3D12ComputeEncoder::buildAccelerationStructure(AccelerationStructureHandle dst,
                                                     const AccelerationStructureBuildDesc &desc, BufferHandle scratch,
                                                     uint64_t offset)
{
    refitAccelerationStructure({}, dst, desc, scratch, offset);
}

void D3D12ComputeEncoder::refitAccelerationStructure(AccelerationStructureHandle src, AccelerationStructureHandle dst,
                                                     const AccelerationStructureBuildDesc &desc, BufferHandle scratch,
                                                     uint64_t offset)
{
    requireActive();
    requireCompute("DXR build");
    check(m_device && m_owner && m_device->structure(dst).type == desc.type, "Invalid DXR build target");
    Inputs inputs(*m_device, desc);
    const auto sizes = m_device->queryAccelerationStructureSizes(desc);
    auto &target = m_device->m_structures.at(dst.index);
    check(m_device->isRetirementComplete(m_device->m_buffers.at(target.storage.index).pendingUses),
          "DXR target still referenced by GPU work");
    check(m_device->resolveBufferSize(target.storage) >= sizes.accelerationStructureSize && !(offset % alignment),
          "DXR result size or scratch alignment invalid");
    auto *temp = static_cast<ID3D12Resource *>(m_device->resolveBuffer(scratch));
    check(temp && (descriptors::resource(temp).Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), "DXR scratch must support UAV");
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
    build.Inputs = inputs.native;
    build.DestAccelerationStructureData = m_device->getAccelerationStructureGpuId(dst);
    build.ScratchAccelerationStructureData =
        address(*m_device, scratch, offset, src.isNull() ? sizes.buildScratchSize : sizes.updateScratchSize);
    if (!src.isNull())
    {
        const auto &source = m_device->structure(src);
        check(source.built && source.type == desc.type && source.flags == desc.buildFlags &&
                  any(source.flags & Flags::allowUpdate) && source.count == inputs.native.NumDescs,
              "Incompatible DXR refit");
        build.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
        build.SourceAccelerationStructureData = m_device->getAccelerationStructureGpuId(src);
        m_owner->trackBuffer(source.storage);
    }
    ComPtr<ID3D12GraphicsCommandList4> list;
    check(SUCCEEDED(static_cast<ID3D12GraphicsCommandList *>(m_commandList)->QueryInterface(IID_PPV_ARGS(&list))),
          "DXR requires GraphicsCommandList4");
    auto prepare = [&](BufferHandle h) {
        check(h != scratch, "DXR input aliases scratch");
        m_owner->trackBuffer(h);
        m_device->transitionBuffer(m_commandList, h, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    };
    std::vector<BufferHandle> children;
    if (desc.type == AccelerationStructureType::topLevel)
    {
        check(!desc.referencedBlases.empty(), "Missing DXR TLAS dependencies");
        children.reserve(desc.referencedBlases.size());
        for (auto h : desc.referencedBlases)
        {
            const auto &child = m_device->structure(h);
            check(child.type == AccelerationStructureType::bottomLevel && child.built, "Invalid DXR TLAS dependency");
            m_owner->trackBuffer(child.storage);
            children.push_back(child.storage);
        }
        prepare(desc.instanceBuffer);
    }
    for (const auto &g : desc.geometries)
    {
        prepare(g.vertexBuffer);
        if (g.indexCount)
            prepare(g.indexBuffer);
    }
    m_owner->trackBuffer(target.storage);
    m_owner->trackBuffer(scratch);
    m_device->transitionBuffer(m_commandList, scratch, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    D3D12_RESOURCE_BARRIER barriers[2]{};
    barriers[0].Type = barriers[1].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    barriers[0].UAV.pResource = static_cast<ID3D12Resource *>(m_device->resolveBuffer(target.storage));
    barriers[1].UAV.pResource = temp;
    list->ResourceBarrier(2, barriers);
    target.dependencies = std::move(children);
    target.flags = desc.buildFlags;
    target.count = inputs.native.NumDescs;
    target.built = true;
}
} // namespace demo::rhi::d3d12
