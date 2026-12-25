#pragma once
#include "../../../rhi/RHIDevice.h"
#include "../../gpu_scene/MeshRecord.h"
#include <array>
#include <stdexcept>

namespace demo
{
    // Metal 4 opaque, two-sided triangles. Input positions are in clip space.
    struct alignas(16) TVB2Triangle
    {
        float a[4], b[4], c[4];
        uint32_t id, padding[3]{};

        static constexpr uint32_t encode(uint32_t cluster, uint32_t local)
        {
            if (!cluster || cluster > 0x3fffff || local > 1023)
                throw std::out_of_range("Invalid TVB2 triangle ID");
            return (cluster << 10) | local;
        }
    };
    static_assert(sizeof(TVB2Triangle) == 64);

    struct TVB2Draw
    {
        const MeshRecord* mesh;
        glm::mat4 clipFromLocal;
    };

    // One workspace per in-flight frame. Keep buffers alive through GPU completion.
    class TVB2Pass final
    {
        friend class TVB2Surface;
    public:
        TVB2Pass(rhi::Device&, rhi::Extent2D, uint32_t maxTriangles, uint32_t binCapacity = 256);
        ~TVB2Pass();
        TVB2Pass(const TVB2Pass&) = delete;
        TVB2Pass& operator=(const TVB2Pass&) = delete;

        // Caller supplies a resident buffer of count TVB2Triangle records and
        // synchronizes its producer. Output is ready for compute reads.
        void record(rhi::CommandBuffer&, rhi::BufferHandle triangles, uint32_t count) const;
        // Opaque MeshPool draws, in caller order. The global triangle ordinal
        // plus 1024 is the ID, so each consecutive 1024 triangles form a cluster.
        void recordIndexed(rhi::CommandBuffer&, std::span<const TVB2Draw>) const;
        rhi::BufferHandle visibility() const { return buffers[0]; }
        rhi::BufferHandle binCounts() const { return buffers[1]; }

    private:
        void recordImpl(rhi::CommandBuffer&, rhi::BufferHandle, uint32_t, std::span<const TVB2Draw>) const;
        void release();
        rhi::Device& device;
        rhi::Extent2D size;
        uint32_t limit, capacity;
        rhi::ShaderLibraryHandle library{};
        std::array<rhi::PipelineHandle,3> pipelines{};
        std::array<rhi::BufferHandle,4> buffers{};
    };
}
