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
    struct Params { glm::mat4 vp; uint32_t width,height,capacity,phase; glm::vec4 lightBias; glm::uvec2 origin; uint32_t pitch,shadow; glm::mat4 previousVP; } pc{};
    static_assert(sizeof(Params)==176);
    rhi::Queue* queue{};
    rhi::SubmissionToken submitted{};
    std::unique_ptr<rhi::CommandAllocator> allocator;
    std::unique_ptr<rhi::CommandBuffer> worker;
    rhi::Device& device;
    rhi::ArgumentLayoutHandle resources{}, materials{};
    rhi::ArgumentTableHandle table{};
    rhi::ShaderLibraryHandle library{};
    rhi::PipelineHandle compute{}, resolve{};
    rhi::BufferHandle bins{}, hits{};
    rhi::Extent2D size{};
    bool materialBins{};
    using Stage=rhi::ShaderStage;
    using State=rhi::ResourceState;
public:
    explicit FrontierVisibility(rhi::Device& d):device(d){}
    FrontierVisibility(const FrontierVisibility&)=delete;
    FrontierVisibility& operator=(const FrontierVisibility&)=delete;
    ~FrontierVisibility()
    {
        if(submitted.isValid() && !queue->isComplete(submitted)) queue->wait(submitted);
        worker.reset();
        allocator.reset();
        if(!table.isNull()) device.destroyArgumentTable(table);
        for(auto b:{bins,hits}) if(!b.isNull()) device.destroyBuffer(b);
        for(auto p:{compute,resolve}) if(!p.isNull()) device.destroyPipeline(p);
        if(!library.isNull()) device.destroyShaderLibrary(library);
        if(!resources.isNull()) device.destroyArgumentLayout(resources);
    }
    rhi::BufferHandle surfaceBuffer() const { return materialBins ? bins:rhi::BufferHandle{}; }
    bool fits(rhi::Extent2D e,rhi::ArgumentLayoutHandle m,bool grouped=false) const
    {
        return size.width==e.width && size.height==e.height && materials==m && materialBins==grouped;
    }
    void init(rhi::Extent2D e, rhi::ArgumentLayoutHandle m,
              std::array<rhi::TextureFormat,3> colors,rhi::TextureFormat depth,bool shadow=false,bool grouped=false)
    {
        using namespace rhi;
        size=e;
        materialBins=grouped && !shadow;
        if(device.queryCapabilities().extensionAsyncCompute && !std::getenv("MGIP_VB2_SERIAL")){
            queue=device.getQueue(QueueClass::compute);
            if(queue){
                allocator=device.createCommandAllocator(QueueClass::compute);
                worker=allocator->createCommandBuffer();
            }
        }
        materials=m;
        const auto create=[&](uint64_t bytes,const char* name,uint32_t stride=0) {
            return device.createBuffer({.size=bytes,.usage=BufferUsageFlags::storage,
                .allowArgumentTableBinding=true,.debugName=name,.structuredElementStride=stride});
        };
        // Triangle bins are dead once the visibility buffer is produced.
        // Reuse the allocation for counts + pixel indices + 16-byte surfaces.
        const uint64_t triangleBytes=uint64_t((e.width+15)/16)*((e.height+15)/16)*257*4;
        const uint64_t materialBytes=materialBins?1028+uint64_t(e.width)*e.height*20:0;
        if(materialBytes>UINT32_MAX)throw std::runtime_error("VB2 surface address overflow");
        bins=create(std::max(triangleBytes,materialBytes),"VB2.Bins");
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
            .bindingSchema=schema.view(),.threadgroupSize={64,1,1},
            .bindingABI=device.getBackendInfo().type==BackendType::metal
                ? ComputeBindingABI::materialArgumentBuffer : ComputeBindingABI::standard});
        const std::array stages{ShaderEntry{Stage::vertex,library,"frontierFullscreen"},
                                ShaderEntry{Stage::fragment,library,shadow?"frontierShadowDepth":"frontierResolve"}};
        const std::array dynamics{DynamicState::viewport,DynamicState::scissor};
        std::array<BlendAttachmentState,3> blend{};
        for(auto& b:blend)b.colorWriteMask=ColorComponentFlags::all;
        GraphicsPipelineDesc desc{.shaderStages=stages,.depthState={true,true,CompareOp::always},
            .blendStates=blend,.dynamicStates=dynamics,.renderingInfo={colors,depth},.bindingSchema=schema.view()};
        if(shadow){
            desc.blendStates={};
            desc.renderingInfo={{},depth};
        }
        desc.rasterState.cullMode=CullMode::none;
        desc.rasterState.topology=PrimitiveTopology::triangleList;
        resolve=device.createGraphicsPipeline(desc);
        if(bins.isNull() || hits.isNull() || table.isNull() || compute.isNull() || resolve.isNull())
            throw std::runtime_error("Could not initialize Frontier VB2");
    }
    bool record(rhi::CommandBuffer& graphics,const glm::mat4& vp,uint32_t capacity,
                rhi::ArgumentTableHandle textures,const std::array<rhi::BufferHandle,5>& inputs,
                std::span<const glm::mat4> cascades={},uint32_t tileSize=0,glm::vec4 lightBias={},glm::mat4 previousVP=glm::mat4(0))
    {
        using namespace rhi;
        const bool shadow=!cascades.empty();
        if(worker){
            if(submitted.isValid() && !queue->isComplete(submitted)) queue->wait(submitted);
            allocator->reset(submitted);
            worker->begin(*allocator);
        }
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
        auto& producer=worker?*worker:graphics;
        const BufferBarrier scratch[]={{bins,State::Undefined,State::ShaderWrite},
                                       {hits,State::Undefined,State::ShaderWrite}};
        producer.resourceBarrier({},scratch);
        auto dispatch=[&](CommandBuffer& cmd,uint32_t phase,uint32_t x,uint32_t y,const char* name) {
            pc.phase=phase;
            cmd.beginEvent(name);
            auto* enc=cmd.beginComputePass();
            enc->setPipeline(compute);
            enc->setArgumentTable(0,textures);
            enc->setArgumentTable(1,table);
            enc->setRootConstants(kPrimaryRootConstantsSlot,std::as_bytes(std::span{&pc,1}));
            enc->dispatch({x,y,1});
            cmd.endEncoding();
            cmd.barrier(StageFlags::compute,StageFlags::compute,HazardFlags::bufferWrites);
            cmd.endEvent();
        };
        auto filterAndRaster=[&](CommandBuffer& cmd){
            dispatch(cmd,1,std::min(capacity,65535u),capacity<=8192?16u:(capacity+65534)/65535,"VB2.TriangleFilter");
            dispatch(cmd,2,(pc.width+15)/16,(pc.height+15)/16,"VB2.BinRaster");
        };
        pc={vp,size.width,size.height,capacity,0,lightBias,{},size.width,uint32_t(shadow),previousVP};
        if(shadow) pc.width=pc.height=tileSize;
        const uint32_t groups=(pc.width*pc.height+63)/64;
        for(uint32_t i=0;i<(shadow?cascades.size():1u);++i){
            if(shadow){
                const auto columns=size.width/tileSize;
                pc.origin=glm::uvec2(i%columns,i/columns)*tileSize;
                pc.vp=cascades[i];
            }
            dispatch(producer,0,std::min(groups,65535u),(groups+65534)/65535,"VB2.Clear");
            if(shadow) filterAndRaster(producer);
        }
        if(worker){
            worker->end();
            CommandBuffer* lists[]={worker.get()};
            // Packed casters and textures may have just been uploaded on graphics.
            const SubmitWaitPoint upload{.submission=device.getQueue(QueueClass::graphics)->lastSubmittedToken()};
            const auto waits=shadow && upload.isValid()?std::span{&upload,1}:std::span<const SubmitWaitPoint>{};
            submitted=queue->submit({.commandBuffers=lists,.waitPoints=waits,
                .debugLabel=shadow?"VB2.Atlas":"VB2.Clear"});
            graphics.computeDependency=submitted;
        }
        if(!shadow){
            const BufferBarrier inputsReady[]={{inputs[2],State::IndirectArgument,State::ShaderRead},
                                               {inputs[3],State::IndirectArgument,State::ShaderRead}};
            graphics.resourceBarrier({},inputsReady);
            filterAndRaster(graphics);
            if(materialBins){
                const auto x=std::min(groups,65535u),y=(groups+65534)/65535;
                dispatch(graphics,4,4,1,"VB2.ClearMaterialBins");
                dispatch(graphics,5,x,y,"VB2.ClassifyMaterials");
                dispatch(graphics,6,1,1,"VB2.PrefixMaterials");
                dispatch(graphics,7,x,y,"VB2.ScatterMaterials");
                dispatch(graphics,8,x,y,"VB2.ComputeMaterials");
                if(lightBias.y>0)dispatch(graphics,9,x,y,"VB2.FinalizeSurfaces");
            }
        }
        graphics.barrier(StageFlags::compute,StageFlags::fragmentShader,HazardFlags::bufferWrites);
        return worker!=nullptr;
    }
    void shade(rhi::RenderEncoder& enc,rhi::ArgumentTableHandle textures,int layer=-1) const
    {
        enc.setPipeline(resolve);
        enc.setArgumentTable(Stage::fragment,0,textures);
        enc.setArgumentTable(Stage::fragment,1,table);
        auto resolveParams=pc;
        if(layer>=0){
            resolveParams.phase=3;
            const uint32_t columns=size.width/pc.width;
            resolveParams.origin=glm::uvec2(layer%columns,layer/columns)*pc.width;
        }
        enc.setRootConstants(Stage::fragment,kPrimaryRootConstantsSlot,std::as_bytes(std::span{&resolveParams,1}));
        enc.draw({.vertexCount=3});
    }
};
}
