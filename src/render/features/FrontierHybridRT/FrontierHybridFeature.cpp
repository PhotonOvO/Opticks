#include "FrontierHybridFeature.h"
#if !defined(MGIP_FRONTIER_NRD)
namespace demo {
bool FrontierHybridFeature::available() noexcept { return false; }
void FrontierHybridFeature::deactivate() {}
void FrontierHybridFeature::schedule(PassExecutor&, IndirectLighting&) {
    throw std::runtime_error("Frontier HybridRT requires the official NRD SDK");
}
}
#else
#include "../../frame/FrameOperations.h"
#include "HybridStageBindings.h"
#include "_autogen/shader.frontier_hybrid.slang.h"
#include "../../../core/logger.h"
#include <algorithm>
#include <cstring>
#include <cmath>
#include <bit>
#include <glm/gtc/type_ptr.hpp>

namespace demo {
namespace {
using namespace rhi;
using namespace hybrid;
using S=ResourceState;
using A=ArgumentType;
using B=BufferUsageFlags;
}

struct FrontierHybridFeature::State {
 Device& d;
 FilterRt filter;
 FilterRt::Inputs inputs;
 Extent2D size;
 PipelineHandle pipeline{};
 ShaderLibraryHandle library{};
 std::array<ArgumentLayoutHandle,3> layouts{};
 std::array<FrameSlot,3> slots{};
 std::array<FilterRt::Texture,12> images{};
 std::array<BufferHandle,6> buffers{};
 uint64_t revision{};
 uint32_t serial{},frame{};
 bool valid{},initialized{};
 float previousTime{};
 glm::mat4 previousView{1},previousProjection{1};
 FrontierHybridSettings previous{};
 Queue* owner{};
 SubmissionToken latest{};

 State(Device& device,Extent2D extent):d(device),filter(device),size(extent){}
 ~State(){
   if(latest.isValid() && !owner->isComplete(latest))owner->wait(latest);
   for(auto& f:slots){
     for(auto t:{f.srv,f.uav,f.compact,f.sampler})if(!t.isNull())d.destroyArgumentTable(t);
     if(!f.timings.isNull())d.destroyQueryPool(f.timings);
     if(!f.readback.isNull())d.destroyBuffer(f.readback);
   }
   if(!pipeline.isNull())d.destroyPipeline(pipeline);
   if(!library.isNull())d.destroyShaderLibrary(library);
   for(auto layout:layouts)if(!layout.isNull())d.destroyArgumentLayout(layout);
   for(auto& t:images){
     if(!t.view.isNull())d.destroyTextureView(t.view);
     if(!t.image.isNull())d.destroyTexture(t.image);
   }
   for(auto b:buffers)if(!b.isNull())d.destroyBuffer(b);
 }
 void initialize(){
   if(!size.width || !size.height || size.width>16384 || size.height>16384)
     throw std::runtime_error("Unsupported Frontier HybridRT extent");
   filter.initialize(uint16_t(size.width),uint16_t(size.height));
   for(unsigned i=0;i<images.size();++i){
     auto format=i==4?TextureFormat::r32Sfloat:TextureFormat::rgba16Sfloat;
     auto& t=images[i];
     t.image=d.createTexture({.format=format,.usage=TextureUsageFlags::storage|TextureUsageFlags::sampled|TextureUsageFlags::transferSrc,
       .extent={size.width,size.height,1},.debugName="Frontier.HybridRT"});
     t.view=d.createTextureView({t.image,format});
     if(t.view.isNull())throw std::runtime_error("Frontier HybridRT texture allocation failed");
     if(i>=1 && i<=7) inputs[signals[i-1]]=t;
   }
   const uint64_t pixels=uint64_t(size.width)*size.height;
   const uint64_t tileCount=uint64_t((size.width+7)/8)*((size.height+7)/8);
   const uint64_t bytes[]={pixels*32,pixels*32,tileCount*4,16,64,16};
   for(unsigned i=0;i<buffers.size();++i){
     auto usage=B::storage;
     if(i==3)usage=usage|B::indirect;
     if(i==4)usage=usage|B::transferSrc;
     buffers[i]=d.createBuffer({.size=bytes[i],.usage=usage,.allowIndirectArgument=i==3,
         .allowArgumentTableBinding=true,.debugName="Frontier.ReservoirTiles"});
   }
   std::vector<ArgumentBinding> bindings;
   for(uint32_t i=0;i<=14;++i){
     if(i==8)continue;
     auto type=i==0?A::accelerationStructure:i==2 || i>=10?A::sampledTexture:A::storageBuffer;
     bindings.push_back({i,type,ShaderStage::compute});
   }
   bindings.push_back({16,A::sampledTexture,ShaderStage::compute,GPUGeometryMaterialDB::kMaxBindlessMaterialTextures,true});
   layouts[0]=d.createArgumentLayout({.bindings=bindings});
   bindings.clear();
   for(uint32_t i=0;i<17;++i)bindings.push_back({i,i<12?A::storageTexture:A::storageBuffer,ShaderStage::compute});
   layouts[1]=d.createArgumentLayout({.bindings=bindings});
   bindings={{0,A::sampler,ShaderStage::compute}};
   layouts[2]=d.createArgumentLayout({.bindings=bindings});
   const RootBindingDesc root{kPrimaryRootConstantsSlot,RootBindingKind::constants,ShaderStage::compute,sizeof(Constants),4u};
   const PipelineBindingSchemaStorage schema{layouts,std::span{&root,1}};
   library=d.createShaderLibrary({.format=ShaderIRFormat::spirv,.data=std::as_bytes(std::span{shader_frontier_hybrid_slang}),.debugName="Frontier.HybridRT"});
   pipeline=d.createComputePipeline({.shaderStage={.stage=ShaderStage::compute,.library=library,.entryPoint="frontierHybridMain"},
      .bindingSchema=schema.view(),.threadgroupSize={8,8,1}});
   for(auto& f:slots){
     f.srv=d.createArgumentTable({.layout=layouts[0]});
     f.uav=d.createArgumentTable({.layout=layouts[1]});
     f.compact=d.createArgumentTable({.layout=layouts[1]});
     f.sampler=d.createArgumentTable({.layout=layouts[2]});
     f.timings=d.createQueryPool(6);
     f.readback=d.createBuffer({.size=64,.usage=B::transferDst,.memoryUsage=MemoryUsage::gpuToCpu});
     std::array<ArgumentWrite,17> out{};
     for(unsigned i=0;i<out.size();++i){
       auto& w=out[i];w.binding=i; w.accessIntent=ArgumentAccessIntent::readWrite;
       if(i<12){w.type=A::storageTexture;w.textureView=images[i].view;}
       else {w.type=A::storageBuffer;w.buffer=buffers[i-12];}
     }
     d.updateArgumentTable(f.uav,out);
     out[15].buffer=buffers[5]; // indirect command buffer must not also be a UAV
     d.updateArgumentTable(f.compact,out);
   }
 }
 void collect(FrameSlot& f){
   if(!f.token.isValid())return;
   if(!owner->isComplete(f.token))throw std::logic_error("HybridRT slot reused before GPU completion");
   auto range=d.mapBufferRange(f.readback,{.size=64,.mode=BufferMapMode::read,.invalidateBeforeRead=true});
   if(!range.succeeded())throw std::runtime_error("HybridRT statistics readback failed");
   uint32_t counters[16];std::memcpy(counters,range.value.data,sizeof(counters));d.unmapBuffer(f.readback);
   if(f.frame<8 || (f.frame%120)==0)
     std::fprintf(stderr,"[FrontierRT] frame=%llu candidates=%u valid=%u temporal=%u rejected=%u shadow=%u diffuse=%u hits=%u spec=%u hits=%u tiles=%u\n",
       static_cast<unsigned long long>(f.frame),counters[0],counters[1],counters[2],counters[3],counters[4],
       counters[5],counters[6],counters[7],counters[8],counters[9]);
   std::array<uint64_t,12> ticks{};
   if((f.frame<8 || f.frame%120==0) && d.getQueryPoolResultsWithAvailability(f.timings,0,ticks)){
     double ms[5]{};
     for(int i=0;i<5;++i){
       if(!ticks[2*i+1] || !ticks[2*i+3] || ticks[2*i+2]<ticks[2*i])break;
       ms[i]=double(ticks[2*i+2]-ticks[2*i])*d.getTimestampPeriodNs()*1e-6;
       if(i==4)std::fprintf(stderr,"[FrontierRT] gpu_ms candidates=%.4f visibility_diffuse=%.4f ggx=%.4f reblur=%.4f composite=%.4f\n",
          ms[0],ms[1],ms[2],ms[3],ms[4]);
     }
   }
   f.token={};
 }
 Constants constants{};
 unsigned nextStage{};
};

bool FrontierHybridFeature::available() noexcept { return true; }

void FrontierHybridFeature::deactivate(){
    if(state) state->valid=false;
    std::erase_if(retired,[](const auto& old){
        return !old->latest.isValid() || old->owner->isComplete(old->latest);
    });
}

void FrontierHybridFeature::schedule(PassExecutor& graph,IndirectLighting& lighting){
    auto& targets=lighting.m_sceneTargets;
    const auto extent=targets.getSceneExtent();
    if(targets.getSceneColorHdrFormat()!=TextureFormat::rgba16Sfloat)
        throw std::runtime_error("Frontier HybridRT requires RGBA16F HDR");
    if(!state || state->size.width!=extent.width || state->size.height!=extent.height){
        auto next=std::make_shared<State>(lighting.m_submission.getRHIDevice(),extent);
        next->initialize();
        if(state) retired.push_back(state);
        state=std::move(next);
    }
    constexpr const char* labels[]={"Frontier.CandidatesTemporal","Frontier.SpatialVisibility",
        "Frontier.DiffuseGI","Frontier.ReflectionTiles","Frontier.GGX","Frontier.REBLUR","Frontier.Composite"};
    static_assert(std::size(labels)==count);
    std::array<demo::TextureHandle,12> images{};
    for(unsigned i=1;i<images.size();++i)
        images[i]=graph.importTexture({.rhiTexture=state->images[i].image,.initialState=S::ShaderWrite});
    std::array<demo::BufferHandle,5> buffers{};
    for(unsigned i=1;i<buffers.size();++i)
        buffers[i]=graph.importBuffer({.rhiBuffer=state->buffers[i]});
    for(unsigned i=0;i<count;++i){
        auto& node=nodes[i];
        const auto step=Stage(i);
        node.name=labels[i];
        node.declare(step,images,buffers);
        node.record=[this,&lighting,step](const PassContext& context){
            if(step==Stage::candidates)prepare(lighting,context);
            auto& view=*state;
            if(unsigned(step)!=view.nextStage++)throw std::logic_error("Missing Frontier signal producer");
            hybrid::recordStage(step,context,lighting.m_sceneTargets.getSceneColorHdrImage(),settings.compact,
                {view.slots.at(context.frameIndex),view.constants,view.pipeline,view.size,view.initialized,
                 view.images,view.buffers,view.filter,view.inputs});
        };
        graph.addPass(node);
    }
}

void FrontierHybridFeature::prepare(IndirectLighting& lighting,const PassContext& context){
    auto& pass=*this;
    const auto& cfg=settings;
    auto* m_rays=lighting.m_rays;
    auto& m_sceneTargets=lighting.m_sceneTargets;
    auto& m_lightingFeature=lighting.m_lightingFeature;
    auto& m_peerLighting=lighting.m_peerLighting;
    auto& m_data=lighting.m_data;
    if(!cfg.enabled || !m_rays || !m_rays->scene.asManager.isValid() || !context.params || !context.params->cameraUniforms)
        throw std::runtime_error("Frontier HybridRT requires a camera and a published TLAS");
    auto& device=lighting.m_submission.getRHIDevice();
    const auto extent=m_sceneTargets.getSceneExtent();
    std::erase_if(retired,[](const auto& old){
        return !old->latest.isValid() || old->owner->isComplete(old->latest);
    });
    auto& state=*pass.state;
    const uint32_t index=context.frameIndex;
    if(index>=std::size(state.slots))throw std::runtime_error("Frontier frame ring exceeds capacity");
    auto& f=state.slots[index];
    state.collect(f);
    auto& scene=m_rays->scene;
    auto& db=scene.geometryMaterialDB;
    const auto textures=db.getBindlessTextureViews();
    if(textures.size()>db.kMaxBindlessMaterialTextures)
        throw std::runtime_error("Frontier material texture capacity exceeded");
    const auto& params=*context.params;
    const auto& camera=*params.cameraUniforms;
    const auto& sun=params.lightSettings;
    const auto& options=params.debugOptions;
    if(options.enableIBL && !m_peerLighting.getIBLEnvironmentLoaded())
        throw std::runtime_error("HybridRT HDR environment unavailable");
    const glm::vec3 forward{-camera.view[0][2],-camera.view[1][2],-camera.view[2][2]};
    const auto points=m_peerLighting.getActivePointLightCount();
    const auto spots=m_lightingFeature.lightResources.getActiveSpotLightCount();
    Constants pc{};
    pc.position=glm::vec4(glm::vec3(camera.cameraPosition),0);
    pc.forward=glm::vec4(forward,0);
    pc.right=glm::vec4(camera.view[0][0],camera.view[1][0],camera.view[2][0],0);
    pc.sun=glm::vec4(glm::dot(sun.direction,sun.direction)>0?glm::normalize(-sun.direction):glm::vec3(0,1,0),1);
    pc.color=glm::vec4(sun.color,float(textures.size()));
    pc.params0={0,float(state.frame&0xffffff),float((cfg.restir?1:0)|(cfg.compact?2:0)),float(cfg.view)};
    pc.params1={cfg.maxDistance,cfg.bias,options.referenceSkyYaw,options.enableIBL?options.iblIntensity:0.f};
    pc.extent={float(extent.width),float(extent.height),1.f/extent.width,1.f/extent.height};
    pc.params2={float(points),float(spots),float(cfg.samples),float(cfg.bounces)};
    pc.inverse=camera.inverseViewProjection;
    uint64_t key=scene.topology;
    auto mix=[&](uint64_t x){key=(key^x)*1099511628211ull;};
    mix(scene.lastUpdate.revision);mix(m_peerLighting.getLightContentKey());
    for(unsigned j=0;j<4;++j){
        mix(std::bit_cast<uint32_t>(pc.sun[j]));
        mix(std::bit_cast<uint32_t>(pc.color[j]));
        mix(std::bit_cast<uint32_t>(pc.params1[j]));
    }
    auto integrator=cfg;
    integrator.view=0;
    const char* reason=!state.initialized ? "new-view-or-size" :
        !state.valid ? "submission" :
        key!=state.revision ? "scene-or-light" :
        pass.cameraCut!=state.serial ? "camera-cut" :
        integrator!=state.previous ? "integrator" :
        camera.projection!=state.previousProjection ? "projection" :
        glm::dot(glm::vec3(state.previousView[0][2],state.previousView[1][2],state.previousView[2][2]),-forward)<.8f ||
        glm::length(glm::vec3(glm::inverse(state.previousView)[3])-glm::vec3(camera.cameraPosition))>5.f ?
        "camera-jump" : nullptr;
    const bool reset=reason!=nullptr;
    pc.params3={reset?0.f:1.f,float(db.getEmissiveLightCount()),lighting.getDDGIConfig().rtSunAngularRadius,0};

    std::vector<ArgumentWrite> writes;
    writes.reserve(14+textures.size());
    writes.push_back({.binding=0,.type=A::accelerationStructure,.accelerationStructure=scene.asManager.getTLAS()});
    auto buffer=[&](uint32_t binding,BufferHandle handle){
        if(handle.isNull())throw std::runtime_error("Frontier scene buffer missing at binding "+std::to_string(binding));
        writes.push_back({.binding=binding,.type=A::storageBuffer,.buffer=handle});
    };
    auto image=[&](uint32_t binding,TextureViewHandle handle){
        if(handle.isNull())throw std::runtime_error("Frontier texture missing at binding "+std::to_string(binding));
        writes.push_back({.binding=binding,.type=A::sampledTexture,.textureView=handle});
    };
    buffer(1,lighting.getRTGIInstanceBuffer());
    // With sky disabled, t2 still needs a live, shader-readable 2D descriptor.
    image(2,m_lightingFeature.iblEnvironmentView.isNull()
        ? m_lightingFeature.iblResources.getDFGLUTView() : m_lightingFeature.iblEnvironmentView);
    const auto pointBuffer=m_peerLighting.getRTGIPointLightBuffer(index);
    const auto spotBuffer=m_peerLighting.getRTGISpotLightBuffer(index);
    if(points || !pointBuffer.isNull())buffer(3,pointBuffer);
    buffer(4,lighting.getRTGeometryVertexArena());buffer(5,lighting.getRTGeometryIndexArena());
    buffer(6,db.getMaterialBuffer());
    if(spots || !spotBuffer.isNull())buffer(7,spotBuffer);
    buffer(9,db.getEmissiveLightBuffer());
    image(10,m_sceneTargets.getSceneDepthImageView());
    for(unsigned g=0;g<3;++g)image(11+g,m_sceneTargets.getSceneGBufferImageView(g));
    image(14,m_sceneTargets.getVelocityView());
    for(unsigned i=0;i<textures.size();++i)if(!textures[i].isNull())
        writes.push_back({.binding=16,.arrayElement=i,.type=A::sampledTexture,.textureView=textures[i]});
    device.updateArgumentTable(f.srv,writes);
    const ArgumentWrite sampler{.binding=0,.type=A::sampler,.sampler=m_data.m_linearRepeatSamplerHandle};
    device.updateArgumentTable(f.sampler,std::span{&sampler,1});

    nrd::CommonSettings settings{};
    settings.resourceSize[0]=settings.resourceSizePrev[0]=settings.rectSize[0]=settings.rectSizePrev[0]=uint16_t(extent.width);
    settings.resourceSize[1]=settings.resourceSizePrev[1]=settings.rectSize[1]=settings.rectSizePrev[1]=uint16_t(extent.height);
    settings.frameIndex=state.frame;
    // Offline warmup reuses the same scene time. Keep the host's fixed 60 Hz step.
    const float dt=params.timeSeconds-state.previousTime;
    settings.timeDeltaBetweenFrames=!reset && dt>0 ? dt*1000.f : 1000.f/60.f;
    settings.accumulationMode=reset?nrd::AccumulationMode::CLEAR_AND_RESTART:nrd::AccumulationMode::CONTINUE;
    std::memcpy(settings.worldToViewMatrix,glm::value_ptr(camera.view),64);
    std::memcpy(settings.viewToClipMatrix,glm::value_ptr(camera.projection),64);
    std::memcpy(settings.worldToViewMatrixPrev,glm::value_ptr(reset?camera.view:state.previousView),64);
    std::memcpy(settings.viewToClipMatrixPrev,glm::value_ptr(reset?camera.projection:state.previousProjection),64);
    for(auto& [_,texture]:state.inputs)texture.state=S::ShaderWrite;
    state.filter.prepare(settings,state.inputs,index);
    lighting.m_policy.onSubmission=[&state,&f,key,time=params.timeSeconds,serial=pass.cameraCut,integrator,view=camera.view,projection=camera.projection]
        (Queue& q,SubmissionToken token){
        state.filter.finish(q,token);
        state.valid=token.isValid();
        if(!state.valid)return;
        state.initialized=true;
        state.latest=f.token=token;state.owner=&q;
        state.previousTime=time;state.revision=key;state.serial=serial;state.previous=integrator;
        state.previousView=view;state.previousProjection=projection;
        f.frame=state.frame++;
    };
    if(reset || state.frame<8)std::fprintf(stderr,"[FrontierRT] frame=%u extent=%ux%u reset=%d reason=%s lights=%u/%u/%u restir=%d compact=%d NRD=REBLUR_DIFFUSE_SPECULAR dispatches=%u\n",
        state.frame,extent.width,extent.height,int(reset),reason?reason:"continue",points,spots,db.getEmissiveLightCount(),int(cfg.restir),int(cfg.compact),state.filter.dispatchCount());
    scene.asManager.bindResidency(*context.commandBuffer);
    state.constants=pc;
    state.nextStage=0;
}
}

#endif
