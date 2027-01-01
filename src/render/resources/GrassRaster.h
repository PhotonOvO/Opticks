#pragma once

#include "../../rhi/RHICommandBuffer.h"
#include "../../rhi/RHIDevice.h"
#include "../../rhi/RHIEncoder.h"
#include "../renderer/RenderTypes.h"
#include "EmbeddedShaderLibrary.h"
#include "GrassDensity.h"
#include "_autogen/grass_raster.slang.h"
#include "_autogen/grass_raster.slang.fp16.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace demo {

// Owned by a retired frame slot. The compute pass writes a packed visibility
// buffer, then the geometry subpass consumes it without ending tile rendering.
class GrassRaster final {
    using Stage = rhi::ShaderStage;
    struct Uniforms {
        glm::mat4 vp, invVP, stableVP, previousVP;
        glm::vec4 eyeRange, size, wind, previousEye;
        glm::vec4 distances;
        glm::uvec4 work;
    };
    static_assert(sizeof(Uniforms) == 352);
    uint32_t firstRow{};
    rhi::Device& device;
    rhi::Extent2D size{};
    rhi::ArgumentLayoutHandle layout{};
    rhi::ArgumentTableHandle table{};
    rhi::ShaderLibraryHandle library{};
    rhi::PipelineHandle clear{}, blades{}, surface{};
    rhi::BufferHandle uniform{}, roots{}, hits{};
    // The entire Bistro field contains 52,318 seeds, before view culling.
    static constexpr size_t capacity = 96u*1024u;
    std::array<std::vector<glm::vec4>,3> visible;

    void upload(rhi::BufferHandle buffer, const void* src, size_t bytes)
    {
        void* data = device.mapBuffer(buffer);
        if (!data) throw std::runtime_error("Failed to map grass input");
        std::memcpy(data, src, bytes);
        device.unmapBuffer(buffer);
    }

public:
    explicit GrassRaster(rhi::Device& d) : device(d) {}
    GrassRaster(const GrassRaster&) = delete;
    GrassRaster& operator=(const GrassRaster&) = delete;
    ~GrassRaster()
    {
        if (!table.isNull()) device.destroyArgumentTable(table);
        for (auto b : {uniform,roots,hits}) if (!b.isNull()) device.destroyBuffer(b);
        for (auto p : {clear,blades,surface}) if (!p.isNull()) device.destroyPipeline(p);
        if (!library.isNull()) device.destroyShaderLibrary(library);
        if (!layout.isNull()) device.destroyArgumentLayout(layout);
    }

    bool fits(rhi::Extent2D e) const { return size.width == e.width && size.height == e.height; }
    void init(rhi::Extent2D extent, std::array<rhi::TextureFormat,3> colors,
              rhi::TextureFormat depth, rhi::TextureFormat hdr)
    {
        using namespace rhi;
        size = extent;
        visible[0].reserve(3072);
        visible[1].reserve(8192);
        visible[2].reserve(24576);
        const auto create = [&](uint64_t bytes, BufferUsageFlags usage, MemoryUsage memory, const char* label) {
            return device.createBuffer({.size=bytes, .usage=usage, .memoryUsage=memory,
                                        .allowArgumentTableBinding=true, .debugName=label});
        };
        uniform = create(sizeof(Uniforms),BufferUsageFlags::uniform,MemoryUsage::cpuToGpu,"Grass.Camera");
        roots = create(capacity*sizeof(glm::vec4),BufferUsageFlags::storage,MemoryUsage::cpuToGpu,"Grass.Seeds");
#ifdef MGIP_GRASS_BLOCKS
        const uint64_t pixels = uint64_t(grass::grassBlockPitch(extent.width)) * grass::grassBlockRows(extent.height);
#else
        const uint64_t pixels = uint64_t(extent.width) * extent.height;
#endif
        hits = create(pixels * sizeof(uint32_t),BufferUsageFlags::storage,MemoryUsage::gpuOnly,"Grass.Visibility");
        const std::array bindings{
            ArgumentBinding{0, ArgumentType::uniformBuffer, Stage::all},
            ArgumentBinding{1, ArgumentType::storageBuffer, Stage::compute},
            ArgumentBinding{2, ArgumentType::storageBuffer, Stage::all}};
        layout = device.createArgumentLayout({.bindings=bindings});
        table = device.createArgumentTable({.layout=layout});
        const std::array writes{
            ArgumentWrite{.binding=0,.type=ArgumentType::uniformBuffer,.buffer=uniform,.size=sizeof(Uniforms)},
            ArgumentWrite{.binding=1,.type=ArgumentType::storageBuffer,.buffer=roots},
            ArgumentWrite{.binding=2,.type=ArgumentType::storageBuffer,.buffer=hits,.accessIntent=ArgumentAccessIntent::readWrite}};
        device.updateArgumentTable(table,writes);
        library = device.queryCapabilities().shaderFloat16
            ? loadEmbeddedSpirvLibrary(device, grass_raster_slang_fp16, "Grass.Raster")
            : loadEmbeddedSpirvLibrary(device, grass_raster_slang, "Grass.Raster");
        const std::array layouts{layout};
        const PipelineBindingSchemaStorage schema{layouts};
        clear = device.createComputePipeline({.shaderStage={Stage::compute,library,"grassClear"},
            .bindingSchema=schema.view(),.threadgroupSize={128,1,1}});
        blades = device.createComputePipeline({.shaderStage={Stage::compute,library,"grassBlades"},
            .bindingSchema=schema.view(),.threadgroupSize={64,1,1}});
        const std::array stages{ShaderEntry{Stage::vertex,library,"grassScreen"},
                                ShaderEntry{Stage::fragment,library,"grassSurface"}};
        const std::array dynamic{DynamicState::viewport, DynamicState::scissor};
        const std::array formats{colors[0],colors[1],colors[2],TextureFormat::rg16Sfloat};
        std::array<BlendAttachmentState,4> blend{};
        for (auto& target : blend) target.colorWriteMask = ColorComponentFlags::all;
        GraphicsPipelineDesc desc{.shaderStages=stages,.depthState={true,true,CompareOp::greaterOrEqual},
            .blendStates=blend,.dynamicStates=dynamic,.renderingInfo={formats,depth},.bindingSchema=schema.view()};
        desc.rasterState.cullMode = CullMode::none;
        desc.rasterState.topology = PrimitiveTopology::triangleList;
        desc.local = {LocalPhase::geometry,depth,hdr,colors[2]};
        surface = device.createGraphicsPipeline(desc);
        if (clear.isNull() || blades.isNull() || surface.isNull())
            throw std::runtime_error("Failed to create grass raster pipelines");
    }

    bool record(rhi::CommandBuffer& cmd, const PassFrameData& params)
    {
        using namespace rhi;
        const auto& camera = *params.cameraUniforms;
        const float range = camera.shadowDirectionAndSlopeBias.x;
        const glm::vec3 eye = camera.cameraPosition;
        const grass::ClipGuard guard(camera.viewProjection);
        float top = 1.f;
        for (auto& bin : visible) bin.clear();
        for (const auto& patch : params.grassPatches)
        {
            const auto offset = glm::vec3(patch.sphere) - eye;
            const float reach = range + patch.sphere.w;
            if (offset.x*offset.x + offset.z*offset.z >= reach*reach) continue;
            const auto center = camera.viewProjection * glm::vec4(glm::vec3(patch.sphere),1.f);
            if (guard.outside(center,patch.sphere.w)) continue;
            for (const auto& root : patch.seeds)
            {
                const auto delta = glm::vec3(root) - eye;
                const float d2 = delta.x*delta.x + delta.z*delta.z;
                if (d2 >= range*range) continue;
                // Conservative guard for a clump's radius, lean and canopy.
                const auto c = camera.viewProjection * glm::vec4(glm::vec3(root),1.f);
                if (guard.outside(c)) continue;
                const float y = c.y - grass::ClipGuard::marginY;
                top = std::min(top, y / std::max(.1f, c.w + (y < 0.f ? -.62f : .62f)));
                visible[grass::tier(d2)].push_back(root);
            }
        }
        const size_t count = visible[0].size()+visible[1].size()+visible[2].size();
        if (!count) return false;
        if (count > capacity) throw std::runtime_error("Grass seed grid exceeds the mobile budget");
        const auto work = grass::workLayout(uint32_t(visible[0].size()),uint32_t(visible[1].size()),
                                            uint32_t(visible[2].size()));
        const float t = params.timeSeconds;
        // Skip screen rows entirely above the canopy, including a guard for
        // the curve and tip width. Restore the full scissor for tile lighting.
        firstRow = uint32_t(std::max(0.f,(top*.5f+.5f)*size.height-16.f));
        const Uniforms data{camera.viewProjection,camera.inverseViewProjection,camera.unjitteredViewProjection,
            camera.prevUnjitteredViewProjection,glm::vec4(eye,range),
            {float(size.width),float(size.height),1.f/size.width,1.f/size.height},
            {t,camera.shadowDirectionAndSlopeBias.z,camera.shadowDirectionAndSlopeBias.y,float(firstRow)},
            glm::inverse(camera.prevView)[3],grass::distances,work};
        upload(uniform,&data,sizeof(data));
        auto* dst = static_cast<glm::vec4*>(device.mapBuffer(roots));
        if (!dst) throw std::runtime_error("Failed to map grass seeds");
        for (const auto& bin : visible)
        {
            if (!bin.empty()) std::memcpy(dst,bin.data(),bin.size()*sizeof(glm::vec4));
            dst += bin.size();
        }
        device.unmapBuffer(roots);
        const BufferBarrier prepare{hits,ResourceState::Undefined,ResourceState::ShaderWrite};
        cmd.resourceBarrier({}, std::span{&prepare,1});
        auto dispatch = [&](PipelineHandle pipeline,uint32_t groups) {
            auto* enc = cmd.beginComputePass();
            enc->setPipeline(pipeline);
            enc->setArgumentTable(0,table);
            enc->dispatch({groups,1,1});
            cmd.endEncoding();
        };
        cmd.beginEvent("Grass.SoftwareRaster");
#ifdef MGIP_GRASS_BLOCKS
        // Only the clear covers whole blocks. Keep the original blade limits and scissor.
        const uint32_t rows = grass::grassBlockRows(size.height) - grass::grassBlockFirstRow(firstRow);
        dispatch(clear,(grass::grassBlockPitch(size.width)*rows+127u)/128u);
#else
        dispatch(clear,(size.width*(size.height-firstRow)+127)/128);
#endif
        cmd.barrier(StageFlags::compute,StageFlags::compute,HazardFlags::bufferWrites);
        dispatch(blades,(work.z+63u)/64u);
        cmd.barrier(StageFlags::compute,StageFlags::fragmentShader,HazardFlags::bufferWrites);
        cmd.endEvent();
        return true;
    }

    void resolve(rhi::RenderEncoder& enc) const
    {
        enc.setPipeline(surface);
        enc.setScissor({{0,int32_t(firstRow)},{size.width,size.height-firstRow}});
        enc.setArgumentTable(Stage::fragment,0,table);
        enc.draw({.vertexCount=3});
        enc.setScissor({{0,0},size});
    }
};
} // namespace demo
