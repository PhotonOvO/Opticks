#pragma once
#include "../../../rhi/RHIDevice.h"
#include "../../../rhi/RHICommandBuffer.h"
#include "../../resources/EmbeddedShaderLibrary.h"
#include "../../resources/ArgumentTables.h"
#include "_autogen/shader.frontier_vb.slang.h"

namespace demo
{
// One workspace per retired frame slot. Geometry and material tables remain
// owned by the scene. A new visibility pass never maps or reads back counts.
class FrontierVisibility final
{
    struct Params { glm::mat4 vp; uint32_t width,height,capacity,phase; } pc{};
    static_assert(sizeof(Params)==80);
    rhi::Device& device;
    rhi::ArgumentLayoutHandle resources{}, materials{};
    rhi::ArgumentTableHandle table{};
    rhi::ShaderLibraryHandle library{};
    rhi::PipelineHandle compute{}, resolve{};
    rhi::BufferHandle bins{}, hits{};
    rhi::Extent2D size{};
    using Stage=rhi::ShaderStage;
    using State=rhi::ResourceState;
public:
    explicit FrontierVisibility(rhi::Device& d):device(d){}
    FrontierVisibility(const FrontierVisibility&)=delete;
    FrontierVisibility& operator=(const FrontierVisibility&)=delete;
    ~FrontierVisibility()
    {
        if(!table.isNull()) device.destroyArgumentTable(table);
        for(auto b:{bins,hits}) if(!b.isNull()) device.destroyBuffer(b);
        for(auto p:{compute,resolve}) if(!p.isNull()) device.destroyPipeline(p);
        if(!library.isNull()) device.destroyShaderLibrary(library);
        if(!resources.isNull()) device.destroyArgumentLayout(resources);
    }
    bool fits(rhi::Extent2D e,rhi::ArgumentLayoutHandle m) const
    {
        return size.width==e.width && size.height==e.height && materials==m;
    }
    void init(rhi::Extent2D e, rhi::ArgumentLayoutHandle m,
              std::array<rhi::TextureFormat,3> colors,rhi::TextureFormat depth)
    {
        using namespace rhi;
        size=e;
        materials=m;
        const auto create=[&](uint64_t bytes,const char* name,uint32_t stride=0) {
            return device.createBuffer({.size=bytes,.usage=BufferUsageFlags::storage,
                .allowArgumentTableBinding=true,.debugName=name,.structuredElementStride=stride});
        };
        bins=create(uint64_t((e.width+15)/16)*((e.height+15)/16)*257*4,"VB2.Bins");
        hits=create(uint64_t(e.width)*e.height*8,"VB2.DepthAndID",8);
        std::array<ArgumentBinding,7> bindings{};
        for(uint32_t i=0;i<bindings.size();++i)
            bindings[i]={i,ArgumentType::storageBuffer,Stage::all};
        resources=device.createArgumentLayout({.bindings=bindings});
        table=device.createArgumentTable({.layout=resources});
        library=loadEmbeddedSpirvLibrary(device,shader_frontier_vb_slang,"Frontier.VB2");
        const std::array layouts{materials,resources};
        const RootBindingDesc root{kPrimaryRootConstantsSlot,RootBindingKind::constants,Stage::all,sizeof(Params),4u};
        const PipelineBindingSchemaStorage schema{layouts,std::span{&root,1}};
        compute=device.createComputePipeline({.shaderStage={Stage::compute,library,"frontierVisibility"},
            .bindingSchema=schema.view(),.threadgroupSize={64,1,1}});
        const std::array stages{ShaderEntry{Stage::vertex,library,"frontierFullscreen"},
                                ShaderEntry{Stage::fragment,library,"frontierResolve"}};
        const std::array dynamics{DynamicState::viewport,DynamicState::scissor};
        std::array<BlendAttachmentState,3> blend{};
        for(auto& b:blend)b.colorWriteMask=ColorComponentFlags::all;
        GraphicsPipelineDesc desc{.shaderStages=stages,.depthState={true,true,CompareOp::always},
            .blendStates=blend,.dynamicStates=dynamics,.renderingInfo={colors,depth},.bindingSchema=schema.view()};
        desc.rasterState.cullMode=CullMode::none;
        desc.rasterState.topology=PrimitiveTopology::triangleList;
        resolve=device.createGraphicsPipeline(desc);
        if(bins.isNull() || hits.isNull() || table.isNull() || compute.isNull() || resolve.isNull())
            throw std::runtime_error("Could not initialize Frontier VB2");
    }
    void record(rhi::CommandBuffer& cmd,const glm::mat4& vp,uint32_t capacity,
                rhi::ArgumentTableHandle textures,const std::array<rhi::BufferHandle,5>& inputs)
    {
        using namespace rhi;
        std::array<ArgumentWrite,7> writes{};
        for(uint32_t i=0;i<writes.size();++i)
        {
            auto& w=writes[i];
            w.binding=i;
            w.type=ArgumentType::storageBuffer;
            w.buffer=i<5?inputs[i]:(i==5?bins:hits);
            if(w.buffer.isNull())throw std::runtime_error("Missing VB2 buffer");
            if(i>=5)w.accessIntent=ArgumentAccessIntent::readWrite;
        }
        device.updateArgumentTable(table,writes);
        const BufferBarrier transitions[]={{inputs[2],State::IndirectArgument,State::ShaderRead},
            {inputs[3],State::IndirectArgument,State::ShaderRead},{bins,State::Undefined,State::ShaderWrite},
            {hits,State::Undefined,State::ShaderWrite}};
        cmd.resourceBarrier({},transitions);
        pc={vp,size.width,size.height,capacity,0};
        auto dispatch=[&](uint32_t phase,uint32_t x,uint32_t y,const char* name) {
            pc.phase=phase;
            cmd.beginEvent(name);
            auto* enc=cmd.beginComputePass();
            enc->setPipeline(compute);
            enc->setArgumentTable(0,textures);
            enc->setArgumentTable(1,table);
            enc->setRootConstants(kPrimaryRootConstantsSlot,std::as_bytes(std::span{&pc,1}));
            enc->dispatch({x,y,1});
            cmd.endEncoding();
            cmd.barrier(StageFlags::compute,StageFlags::compute|StageFlags::fragmentShader,HazardFlags::bufferWrites);
            cmd.endEvent();
        };
        uint32_t groups=(size.width*size.height+63)/64;
        dispatch(0,std::min(groups,65535u),(groups+65534)/65535,"VB2.Clear");
        dispatch(1,std::min(capacity,65535u),(capacity+65534)/65535,"VB2.TriangleFilter");
        dispatch(2,(size.width+15)/16,(size.height+15)/16,"VB2.BinRaster");
    }
    void shade(rhi::RenderEncoder& enc,rhi::ArgumentTableHandle textures) const
    {
        enc.setPipeline(resolve);
        enc.setArgumentTable(Stage::fragment,0,textures);
        enc.setArgumentTable(Stage::fragment,1,table);
        enc.setRootConstants(Stage::fragment,kPrimaryRootConstantsSlot,std::as_bytes(std::span{&pc,1}));
        enc.draw({.vertexCount=3});
    }
};
}
