#include "GrassRaster.h"
#include "../../../rhi/RHICommandBuffer.h"
#include "../../renderer/RenderTypes.h"
#include "_autogen/HMobileGrass.metallib.h"
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>
#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace demo
{
    using namespace rhi;
    static constexpr uint32_t contactPixels = 1024u*1024u;

    StaticOccluders::StaticOccluders(Device& dev, TextureFormat format, const PassContext& context, uint64_t epoch)
        : device(dev), source(context.params->staticOccluders.data()), version(epoch),
          count(uint32_t(context.params->staticOccluders.size()))
    {
        constexpr auto vs=ShaderStage::vertex;
        const RootBindingDesc roots[]={{0,RootBindingKind::gpuPointer,vs,8,8}};
        // Metal places vertex streams after roots (buffer 1 in staticDepthVertex).
        // Binding the handle also tracks its lifetime and GPU residency. A raw
        // address alone leaves the static geometry out of the command buffer's set.
        const VertexBindingDesc streams[]={{0,sizeof(glm::vec4)}};
        auto library=device.createShaderLibrary({ShaderIRFormat::metalLibrary,
            std::as_bytes(std::span{grass_lib}),"Static depth"});
        try
        {
            const ShaderEntry shaders[]={{vs,library,"staticDepthVertex"}};
            pipeline=device.createGraphicsPipeline({
                .shaderStages=shaders,.vertexInput={.bindings=streams},
                .rasterState={.cullMode=CullMode::back},
                .depthState={true,true,CompareOp::greaterOrEqual},
                .renderingInfo={.depthFormat=format},.bindingSchema={.rootBindings=roots}});
            const auto bytes=context.params->staticOccluders.size_bytes();
            vertices=device.createBuffer({bytes,BufferUsageFlags::vertex,MemoryUsage::cpuToGpu});
            if (pipeline.isNull() || vertices.isNull()) throw std::runtime_error("Static depth initialization failed");
            auto* dest=device.mapBuffer(vertices);
            if (!dest) throw std::runtime_error("Static occluder upload failed");
            // Only the depth prepass uses this copy. Partition complete
            // triangles by centroid without changing winding or positions.
            const auto in = context.params->staticOccluders;
            std::vector<uint32_t> order;
            order.reserve(count/3);
            for (uint32_t i=0; i+2<count; i+=3) order.push_back(i);
            auto* out = static_cast<glm::vec4*>(dest);
            const auto partition = [&](auto&& self, uint32_t first, uint32_t end) -> void {
                if (first==end) return;
                glm::vec4 lo=in[order[first]], hi=lo;
                for (uint32_t i=first; i<end; ++i)
                    for (unsigned j=0; j<3; ++j)
                    {
                        lo=glm::min(lo,in[order[i]+j]);
                        hi=glm::max(hi,in[order[i]+j]);
                    }
                const auto half=(hi-lo)*.5f;
                if (end-first <= 512)
                {
                    batches.push_back({lo+half,half,3*first,3*(end-first)});
                    for (uint32_t i=first; i<end; ++i)
                        std::memcpy(out+3*i,in.data()+order[i],3*sizeof(glm::vec4));
                    return;
                }
                const unsigned axis = half.x > half.z ? 0 : 2;
                const auto key = [&](uint32_t i) { return in[i][axis]+in[i+1][axis]+in[i+2][axis]; };
                const uint32_t mid = first+(end-first)/2;
                std::nth_element(order.begin()+first,order.begin()+mid,order.begin()+end,
                                 [&](uint32_t a, uint32_t b) { return key(a)<key(b); });
                self(self,first,mid);
                self(self,mid,end);
            };
            partition(partition,0,uint32_t(order.size()));
            device.unmapBuffer(vertices);
        }
        catch (...)
        {
            if (!pipeline.isNull()) device.destroyPipeline(pipeline);
            if (!vertices.isNull()) device.destroyBuffer(vertices);
            device.destroyShaderLibrary(library);
            throw;
        }
        device.destroyShaderLibrary(library);
    }

    StaticOccluders::~StaticOccluders()
    {
        device.destroyBuffer(vertices);
        device.destroyPipeline(pipeline);
    }

    bool StaticOccluders::matches(const PassContext& context, uint64_t epoch) const
    {
        return version==epoch && source==context.params->staticOccluders.data() &&
               count==context.params->staticOccluders.size();
    }

    void StaticOccluders::draw(const PassContext& context, RenderEncoder& enc) const
    {
        enc.setPipeline(pipeline);
        enc.setRootPointer(ShaderStage::vertex,0,context.cameraAlloc.gpu);
        enc.bindVertexBuffer(0,vertices,0);
        const auto& camera=*static_cast<const shaderio::CameraUniforms*>(context.cameraAlloc.cpuPtr);
        const auto rows=glm::transpose(camera.viewProjection);
        const glm::vec4 planes[]={rows[3]-rows[0],rows[3]+rows[0],rows[3]-rows[1],rows[3]+rows[1]};
        // Merge adjacent visible batches. Skipping a depth-only occluder
        // can only increase the work in the later, independent color pass.
        uint32_t first=0, length=0;
        for (const auto& batch : batches)
        {
            bool visible=true;
            for (const auto& plane : planes)
                if (glm::dot(plane,batch.center)+glm::dot(glm::abs(plane),batch.halfSize)<-.01f)
                {
                    visible=false;
                    break;
                }
            if (visible)
            {
                if (!length) first=batch.first;
                length+=batch.count;
            }
            else if (length)
            {
                enc.draw({.vertexCount=length,.firstVertex=first});
                length=0;
            }
        }
        if (length) enc.draw({.vertexCount=length,.firstVertex=first});
    }

    GrassRaster::GrassRaster(Device& dev, Extent2D size, Formats target)
        : device(dev), capacity(size), formats(target)
    {
        constexpr auto cs = ShaderStage::compute;
        constexpr auto fs = ShaderStage::fragment;
        const auto bindings = [](ShaderStage stage) {
            return std::array{
                RootBindingDesc{0,RootBindingKind::constants,stage,16,16},
                RootBindingDesc{1,RootBindingKind::gpuPointer,stage,8,8},
                RootBindingDesc{2,RootBindingKind::gpuPointer,stage,8,8},
                RootBindingDesc{3,RootBindingKind::gpuPointer,stage,8,8},
                RootBindingDesc{4,RootBindingKind::gpuPointer,stage,8,8}};
        };
        const auto compute = bindings(cs);
        const auto fragment = bindings(fs);
        try
        {
            library = device.createShaderLibrary({
                ShaderIRFormat::metalLibrary,std::as_bytes(std::span{grass_lib}),"Grass raster"});
            clear = device.createComputePipeline({
                .shaderStage = {cs,library,"grassClear"},
                .bindingSchema = {.rootBindings=compute},.threadgroupSize={64,1,1}});
            raster = device.createComputePipeline({
                .shaderStage = {cs,library,"grassRaster"},
                .bindingSchema = {.rootBindings=compute},.threadgroupSize={64,1,1}});
            const ShaderEntry shaders[] = {{ShaderStage::vertex,library,"grassFullscreen"},
                                           {fs,library,"grassResolve"}};
            const BlendAttachmentState colors[4]{};
            composite = device.createGraphicsPipeline({
                .shaderStages = shaders,
                .depthState = {true,true,CompareOp::greaterOrEqual},
                .blendStates = colors,
                .renderingInfo = {.colorFormats=std::span(formats).first(4),.depthFormat=formats[4]},
                .bindingSchema = {.rootBindings=fragment}});
            visibility = device.createBuffer({uint64_t(size.width)*size.height*8,
                BufferUsageFlags::storage | BufferUsageFlags::shaderDeviceAddress,MemoryUsage::gpuOnly,true});
            contact = device.createBuffer({contactPixels*sizeof(uint32_t),
                BufferUsageFlags::storage | BufferUsageFlags::shaderDeviceAddress,MemoryUsage::gpuOnly,true});
            if (contact.isNull() || clear.isNull() || raster.isNull() || composite.isNull() || visibility.isNull())
                throw std::runtime_error("Grass raster initialization failed");
        }
        catch (...) { release(); throw; }
    }

    bool GrassRaster::fits(Extent2D e, Formats target) const
    {
        return capacity.width>=e.width && capacity.height>=e.height && formats==target;
    }

    GrassRaster::~GrassRaster() { release(); }
    void GrassRaster::release()
    {
        if (!contact.isNull()) device.destroyBuffer(contact);
        if (!field.isNull()) device.destroyBuffer(field);
        if (!visibility.isNull()) device.destroyBuffer(visibility);
        for (auto p : {clear,raster,composite}) if (!p.isNull()) device.destroyPipeline(p);
        if (!library.isNull()) device.destroyShaderLibrary(library);
    }

    bool GrassRaster::prepare(const PassContext& context, Extent2D size)
    {
        const auto& camera = *static_cast<const shaderio::CameraUniforms*>(context.cameraAlloc.cpuPtr);
        const auto rows = glm::transpose(camera.viewProjection);
        glm::vec4 planes[] = {rows[3]-rows[0],rows[3]+rows[0],rows[3]-rows[1],rows[3]+rows[1]};
        for (auto& p : planes) p /= glm::length(glm::vec3(p));
        // A conservative sphere includes the complete blade, its sway and
        // the height variation across a tile. Never thin by distance or angle.
        std::vector<GrassTile> active;
        active.reserve(1600);
        bool nearby = false;
        const auto sun = context.params->lightSettings.direction;
        const bool casts = sun.y < -.2f;
        for (const auto& tile : context.params->grassTiles)
        {
            const glm::vec3 center{tile.x+.5f,tile.centerY,tile.z+.5f};
            const auto delta = center-camera.cameraPosition;
            const float limit = 35.f+tile.radius;
            if (glm::dot(delta,delta)>limit*limit) continue;
            const float shadowRange=7.f+tile.radius;
            const bool close = casts && glm::dot(delta,delta) < shadowRange*shadowRange;
            bool outside = false;
            for (const auto& plane : planes)
                if (glm::dot(plane,glm::vec4(center,1)) < -tile.radius - (close ? .6f : 0.f)) { outside=true; break; }
            if (!outside) { active.push_back(tile); nearby |= close; }
        }
        if (active.empty()) return false;
        const uint32_t count = uint32_t(active.size());
        if (count>65535) throw std::runtime_error("Grass visibility index overflow");
        if (count>tileCapacity)
        {
            const auto next = std::max(2048u,count*2);
            const auto handle = device.createBuffer({sizeof(GrassTile)*next,
                BufferUsageFlags::storage | BufferUsageFlags::shaderDeviceAddress,MemoryUsage::cpuToGpu,true});
            if (handle.isNull()) throw std::runtime_error("Grass field allocation failed");
            if (!field.isNull()) device.destroyBuffer(field);
            field=handle;
            tileCapacity=next;
        }
        auto* data=device.mapBuffer(field);
        if (!data) throw std::runtime_error("Grass field mapping failed");
        std::memcpy(data,active.data(),count*sizeof(GrassTile));
        device.unmapBuffer(field);

        auto& cmd=*context.commandBuffer;
        cmd.beginEvent("Grass software raster");
        const auto slope = nearby ? glm::packHalf2x16(glm::vec2(sun.x,sun.z)/-sun.y) : 0u;
        info={size.width,size.height,nearby ? contactPixels : 0u,slope};
        addresses={context.cameraAlloc.gpu,device.getBufferGpuAddress(field),device.getBufferGpuAddress(visibility),
                   device.getBufferGpuAddress(contact)};
        const BufferBarrier buffers[] = {
            {context.transientAllocator->getBufferHandle(),ResourceState::Undefined,ResourceState::ShaderRead,
             context.cameraAlloc.offset,sizeof(shaderio::CameraUniforms)},
            {field,ResourceState::Undefined,ResourceState::ShaderRead},
            {visibility,ResourceState::Undefined,ResourceState::ShaderWrite},
            {contact,ResourceState::Undefined,ResourceState::ShaderWrite}};
        cmd.resourceBarrier({},buffers);
        const auto dispatch = [&](PipelineHandle pipeline, uint32_t x, uint32_t y)
        {
            auto* enc=cmd.beginComputePass();
            enc->setPipeline(pipeline);
            enc->setRootConstants(0,std::as_bytes(std::span{info}));
            for (uint32_t i=0;i<addresses.size();++i) enc->setRootPointer(i+1,addresses[i]);
            enc->dispatch({x,y,1});
            cmd.endEncoding();
        };
        dispatch(clear,(std::max(size.width*size.height,info[2])+63)/64,1);
        cmd.barrier(StageFlags::compute,StageFlags::compute,HazardFlags::bufferWrites);
        dispatch(raster,16,count); // 16 groups x 64 invocations per square metre
        cmd.barrier(StageFlags::compute,StageFlags::fragmentShader,HazardFlags::bufferWrites);
        cmd.endEvent();
        return true;
    }

    void GrassRaster::resolve(RenderEncoder& enc) const
    {
        constexpr auto fs=ShaderStage::fragment;
        enc.setPipeline(composite);
        enc.setRootConstants(fs,0,std::as_bytes(std::span{info}));
        for (uint32_t i=0;i<addresses.size();++i) enc.setRootPointer(fs,i+1,addresses[i]);
        enc.draw({.vertexCount=3});
    }
}
