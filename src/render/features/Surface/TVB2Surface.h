#pragma once
#include "TVB2Pass.h"
#include "../../resources/ShaderInterop.h"
#include <memory>
#include <vector>

namespace demo
{
    // Scene records are borrowed until the current GBuffer pass is recorded.
    struct TVB2Instance
    {
        const MeshRecord* mesh;
        const shaderio::DrawUniforms* draw;
    };

    struct TVB2Target
    {
        rhi::Device* device{};
        rhi::ArgumentLayoutHandle materials{};
        std::array<rhi::TextureFormat,3> colors{};
        rhi::TextureFormat depth{};
        rhi::Extent2D extent{};
    };

    class TVB2Surface final
    {
    public:
        TVB2Surface(TVB2Target target, uint32_t triangles, uint32_t drawCount);
        ~TVB2Surface();
        TVB2Surface(const TVB2Surface&) = delete;
        TVB2Surface& operator=(const TVB2Surface&) = delete;

        bool fits(const TVB2Target&, uint32_t triangles, uint32_t drawCount) const;
        void prepare(rhi::CommandBuffer&, const glm::mat4&, std::span<const TVB2Instance>);
        void resolve(rhi::RenderEncoder&, rhi::ArgumentTableHandle) const;

    private:
        TVB2Target target;
        uint32_t maxTriangles, maxDraws, activeDraws{};
        TVB2Pass pass;
        rhi::PipelineHandle pipeline{};
        rhi::BufferHandle table{};
    };
}
