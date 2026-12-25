#include <cstring>
#include "TVB2Surface.h"
#include "../../../rhi/RHICommandBuffer.h"
#include "_autogen/HMobileTVB2.metallib.h"

namespace demo
{
    using namespace rhi;
    namespace
    {
        struct Params
        {
            uint32_t width, height, count, capacity;
            uint32_t base{}, stride{}, vertexCount{}, firstID{};
            glm::mat4 clipFromLocal{1.f};
        };
        static_assert(sizeof(Params) == 96);
        constexpr auto stage = ShaderStage::compute;
        constexpr RootBindingDesc pointer(uint32_t slot)
        {
            return {slot, RootBindingKind::gpuPointer, stage, 8, 8};
        }
        constexpr RootBindingDesc roots[] = {
            {0, RootBindingKind::constants, stage, sizeof(Params), 16},
            pointer(1), pointer(2), pointer(3), pointer(4), pointer(5), pointer(6)};
    }

    TVB2Pass::TVB2Pass(Device& dev, Extent2D extent, uint32_t maxTriangles, uint32_t binCapacity)
        : device(dev), size(extent), limit(maxTriangles), capacity(binCapacity)
    {
        const uint64_t pixels = uint64_t(size.width) * size.height;
        if (!pixels || pixels > UINT32_MAX - 63 || !limit || limit > UINT32_MAX - 63 || !capacity)
            throw std::invalid_argument("Invalid TVB2 dimensions");
        const uint64_t bins = uint64_t((size.width + 31)/32) * ((size.height + 31)/32);
        if (bins * capacity > UINT32_MAX) throw std::overflow_error("TVB2 bin index overflow");
        try
        {
            library = device.createShaderLibrary({
                ShaderIRFormat::metalLibrary, std::as_bytes(std::span{tvb2_lib}), "HMobile TVB2"});
            constexpr const char* entries[] = {"tvbClear", "tvbFilter", "tvbRaster"};
            for (size_t i = 0; i < pipelines.size(); ++i)
            {
                pipelines[i] = device.createComputePipeline({
                    .shaderStage = {stage, library, entries[i]},
                    .bindingSchema = {.rootBindings = roots}, .threadgroupSize = {64,1,1}});
                if (pipelines[i].isNull()) throw std::runtime_error("TVB2 pipeline unavailable");
            }
            // Polygon in hmobile_tvb2.metal stores five float4 vertices and one uint4.
            const uint64_t bytes[] = {pixels*8, bins*4, bins*capacity*4, uint64_t(limit)*96};
            for (size_t i = 0; i < buffers.size(); ++i)
            {
                buffers[i] = device.createBuffer({bytes[i], BufferUsageFlags::storage |
                    BufferUsageFlags::shaderDeviceAddress | BufferUsageFlags::transferSrc,
                    MemoryUsage::gpuOnly, true});
                if (buffers[i].isNull()) throw std::runtime_error("TVB2 workspace allocation failed");
            }
        }
        catch (...) { release(); throw; }
    }

    void TVB2Pass::release()
    {
        for (auto b : buffers) if (!b.isNull()) device.destroyBuffer(b);
        for (auto p : pipelines) if (!p.isNull()) device.destroyPipeline(p);
        if (!library.isNull()) device.destroyShaderLibrary(library);
    }

    TVB2Pass::~TVB2Pass() { release(); }

    void TVB2Pass::record(CommandBuffer& command, BufferHandle triangles, uint32_t count) const
    {
        recordImpl(command, triangles, count, {});
    }

    void TVB2Pass::recordIndexed(CommandBuffer& command, std::span<const TVB2Draw> draws) const
    {
        uint64_t total = 0;
        for (const auto& draw : draws)
        {
            const auto* mesh = draw.mesh;
            if (!mesh || mesh->alphaMode || mesh->indexCount % 3 || mesh->vertexStride < 12 ||
                mesh->vertexStride % 4 || mesh->vertexBufferOffset % 4 || mesh->indexBufferOffset % 4 ||
                (mesh->indexCount && !mesh->vertexCount))
                throw std::invalid_argument("TVB2 requires indexed opaque triangle lists");
            total += mesh->indexCount / 3;
            if (total > limit || total > UINT32_MAX - 1023u)
                throw std::out_of_range("TVB2 indexed triangle capacity exceeded");
        }
        recordImpl(command, {}, uint32_t(total), draws);
    }

    void TVB2Pass::recordImpl(CommandBuffer& command, BufferHandle triangles, uint32_t count,
                              std::span<const TVB2Draw> draws) const
    {
        if (count > limit) throw std::out_of_range("TVB2 triangle capacity exceeded");
        const Params params{size.width,size.height,count,capacity};
        const uint32_t pixels = size.width*size.height;

        // Root GPU addresses alone do not enroll the allocations in Metal residency.
        std::vector<BufferBarrier> resources;
        for (auto buffer : buffers)
            resources.push_back({buffer, ResourceState::Undefined, ResourceState::ShaderWrite});
        if (draws.empty() && count)
            resources.push_back({triangles, ResourceState::Undefined, ResourceState::ShaderRead,
                                 0, count * sizeof(TVB2Triangle)});
        for (const auto& draw : draws)
        {
            const auto& mesh = *draw.mesh;
            if (!mesh.indexCount) continue;
            resources.push_back({mesh.vertexBuffer, ResourceState::Undefined, ResourceState::ShaderRead,
                                 mesh.vertexBufferOffset, uint64_t(mesh.vertexCount)*mesh.vertexStride});
            resources.push_back({mesh.indexBuffer, ResourceState::Undefined, ResourceState::ShaderRead,
                                 mesh.indexBufferOffset, uint64_t(mesh.indexCount)*4});
        }
        command.resourceBarrier({}, resources);

        const auto dummy = device.getBufferGpuAddress(buffers[0]);
        // All filter invocations use disjoint polygon ranges and atomic bin
        // reservations. Share an encoder until the raster dependency.
        ComputeEncoder* encoder = nullptr;
        const auto dispatch = [&](size_t i, const Params& data, GpuPtr input, GpuPtr indices)
        {
            if (!encoder)
            {
                encoder = command.beginComputePass();
                encoder->setPipeline(pipelines[i]);
                for (uint32_t j = 0; j < buffers.size(); ++j)
                    encoder->setRootPointer(j+2, device.getBufferGpuAddress(buffers[j]));
            }
            encoder->setRootConstants(0, std::as_bytes(std::span{&data,1}));
            encoder->setRootPointer(1, input);
            encoder->setRootPointer(6, indices);
            encoder->dispatch({((i == 1 ? data.count : pixels)+63)/64,1,1});
        };
        const auto sync = [&] {
            command.endEncoding();
            encoder = nullptr;
            command.barrier(StageFlags::compute, StageFlags::compute, HazardFlags::bufferWrites);
        };
        dispatch(0, params, dummy, dummy);
        sync();
        if (!count) return;
        if (draws.empty()) dispatch(1, params, device.getBufferGpuAddress(triangles), dummy);
        uint32_t base = 0;
        for (const auto& draw : draws)
        {
            const auto& mesh = *draw.mesh;
            if (!mesh.indexCount) continue;
            auto vertices = device.getBufferGpuAddress(mesh.vertexBuffer);
            auto indices = device.getBufferGpuAddress(mesh.indexBuffer);
            vertices.value += mesh.vertexBufferOffset;
            indices.value += mesh.indexBufferOffset;
            Params batch{size.width,size.height,mesh.indexCount/3,capacity,base,
                         mesh.vertexStride,mesh.vertexCount,TVB2Triangle::encode(1,0)+base,
                         draw.clipFromLocal};
            dispatch(1, batch, vertices, indices);
            base += batch.count;
        }
        sync();
        dispatch(2, params, dummy, dummy);
        sync();
    }
}

namespace demo
{
    namespace
    {
        static_assert(shaderio::LMetalMaterialTextureCapacity == 512);
        struct alignas(16) SurfaceDraw
        {
            glm::mat4 clipFromLocal, model;
            glm::vec4 baseColor, emissive, factors;
            glm::ivec4 textures;
            int32_t emissiveIndex, workflow;
            uint32_t firstID, stride;
            uint64_t vertices, indices;
        };
        static_assert(sizeof(SurfaceDraw) == 224 && offsetof(SurfaceDraw, vertices) == 208);
    }

    TVB2Surface::TVB2Surface(TVB2Target t, uint32_t triangles, uint32_t drawCount)
        : target(t), maxTriangles(triangles), maxDraws(drawCount),
          pass(*t.device, t.extent, triangles)
    {
        constexpr auto frag = ShaderStage::fragment;
        const ShaderEntry shaders[] = {{ShaderStage::vertex, pass.library, "tvbFullscreen"},
                                       {frag, pass.library, "tvbResolve"}};
        const PipelineArgumentSlotDesc slots[] = {{0, t.materials, frag}};
        const RootBindingDesc bindings[] = {{0,RootBindingKind::constants,frag,16,16},
                                            {1,RootBindingKind::gpuPointer,frag,8,8},
                                            {2,RootBindingKind::gpuPointer,frag,8,8}};
        const BlendAttachmentState colors[3]{};
        pipeline = t.device->createGraphicsPipeline({
            .shaderStages = shaders,
            .depthState = {true,true,CompareOp::always},
            .blendStates = colors,
            .renderingInfo = {.colorFormats=t.colors,.depthFormat=t.depth},
            .bindingSchema = {.argumentSlots=slots,.rootBindings=bindings}});
        if (pipeline.isNull()) throw std::runtime_error("TVB2 resolve unavailable");
        try
        {
            table = t.device->createBuffer({sizeof(SurfaceDraw)*drawCount,
                BufferUsageFlags::storage | BufferUsageFlags::shaderDeviceAddress,MemoryUsage::cpuToGpu,true});
            if (table.isNull()) throw std::runtime_error("TVB2 draw table unavailable");
        }
        catch (...) { t.device->destroyPipeline(pipeline); throw; }
    }

    TVB2Surface::~TVB2Surface()
    {
        target.device->destroyBuffer(table);
        target.device->destroyPipeline(pipeline);
    }

    bool TVB2Surface::fits(const TVB2Target& t, uint32_t triangles, uint32_t drawCount) const
    {
        return target.device == t.device && target.materials == t.materials &&
            target.colors == t.colors && target.depth == t.depth &&
            target.extent.width == t.extent.width && target.extent.height == t.extent.height &&
            triangles <= maxTriangles && drawCount <= maxDraws;
    }

    void TVB2Surface::prepare(CommandBuffer& cmd, const glm::mat4& vp, std::span<const TVB2Instance> scene)
    {
        if (scene.empty() || scene.size() > maxDraws) throw std::invalid_argument("Invalid TVB2 draw count");
        std::vector<TVB2Draw> draws;
        std::vector<SurfaceDraw> data;
        draws.reserve(scene.size());
        data.reserve(scene.size());
        uint32_t first = TVB2Triangle::encode(1,0);
        auto& dev = *target.device;
        for (auto [mesh, draw] : scene)
        {
            if (!mesh || !draw || !mesh->indexCount || mesh->vertexStride != 48)
                throw std::invalid_argument("Expected interleaved MeshPool geometry");
            const auto& d = *draw;
            const auto clip = vp*d.modelMatrix;
            draws.push_back({mesh,clip});
            data.push_back({clip,d.modelMatrix,d.baseColorFactor,d.emissiveFactor,
                {d.metallicFactor,d.roughnessFactor,d.normalScale,d.occlusionStrength},
                {d.baseColorTextureIndex,d.normalTextureIndex,d.metallicRoughnessTextureIndex,d.occlusionTextureIndex},
                d.emissiveTextureIndex,d.materialWorkflow,first,mesh->vertexStride,
                dev.getBufferGpuAddress(mesh->vertexBuffer).value + mesh->vertexBufferOffset,
                dev.getBufferGpuAddress(mesh->indexBuffer).value + mesh->indexBufferOffset});
            first += mesh->indexCount/3;
        }
        activeDraws = static_cast<uint32_t>(data.size());
        auto* mapped = dev.mapBuffer(table);
        if (!mapped) throw std::runtime_error("TVB2 draw table mapping failed");
        std::memcpy(mapped,data.data(),sizeof(SurfaceDraw)*data.size());
        dev.unmapBuffer(table);
        const BufferBarrier read[] = {{table,ResourceState::Undefined,ResourceState::ShaderRead}};
        cmd.resourceBarrier({},read);
        pass.recordIndexed(cmd,draws);
        cmd.barrier(StageFlags::compute,StageFlags::fragmentShader,HazardFlags::bufferWrites);
    }

    void TVB2Surface::resolve(RenderEncoder& encoder, ArgumentTableHandle materials) const
    {
        constexpr auto frag = ShaderStage::fragment;
        const uint32_t info[] = {target.extent.width,target.extent.height,activeDraws,0};
        encoder.setPipeline(pipeline);
        encoder.setArgumentTable(frag,0,materials);
        encoder.setRootConstants(frag,0,std::as_bytes(std::span{info}));
        encoder.setRootPointer(frag,1,target.device->getBufferGpuAddress(pass.visibility()));
        encoder.setRootPointer(frag,2,target.device->getBufferGpuAddress(table));
        encoder.draw({.vertexCount=3});
    }
}
