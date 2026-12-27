#pragma once

#include "../../../rhi/RHIDevice.h"
#include <array>
#include <vector>
#include <glm/vec4.hpp>

namespace demo
{
    struct PassContext;

    // Immutable world-space triangles, shared across frame slots.
    class StaticOccluders final
    {
    public:
        StaticOccluders(rhi::Device&, rhi::TextureFormat, const PassContext&, uint64_t);
        ~StaticOccluders();
        StaticOccluders(const StaticOccluders&) = delete;
        StaticOccluders& operator=(const StaticOccluders&) = delete;
        bool matches(const PassContext&, uint64_t) const;
        void draw(const PassContext&, rhi::RenderEncoder&) const;
    private:
        rhi::Device& device;
        rhi::PipelineHandle pipeline{};
        rhi::BufferHandle vertices{};
        const void* source{};
        uint64_t version{};
        uint32_t count{};
        struct Batch
        {
            glm::vec4 center, halfSize;
            uint32_t first, count;
        };
        std::vector<Batch> batches;
    };

    // Each in-flight slot owns its visibility buffer. Grass is resolved into
    // the ordinary tile attachments before alpha-cutouts and local lighting.
    class GrassRaster final
    {
    public:
        using Formats = std::array<rhi::TextureFormat,5>;
        GrassRaster(rhi::Device&, rhi::Extent2D, Formats);
        ~GrassRaster();
        GrassRaster(const GrassRaster&) = delete;
        GrassRaster& operator=(const GrassRaster&) = delete;
        bool fits(rhi::Extent2D, Formats) const;
        bool prepare(const PassContext&, rhi::Extent2D);
        void resolve(rhi::RenderEncoder&) const;
    private:
        void release();
        rhi::Device& device;
        rhi::Extent2D capacity;
        Formats formats;
        rhi::ShaderLibraryHandle library{};
        rhi::PipelineHandle clear{}, raster{}, composite{};
        rhi::BufferHandle visibility{}, field{}, contact{};
        uint32_t tileCapacity{};
        std::array<uint32_t,4> info{};
        std::array<rhi::GpuPtr,4> addresses{};
    };
}
