#include "FrontierHybridFeature.h"
#if !defined(MGIP_FRONTIER_NRD) && !defined(DEMO_FRONTIER_METAL_HYBRID)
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
#ifdef DEMO_FRONTIER_METAL_HYBRID
#include "_autogen/frontier_hybrid.metallib.h"
#else
#include "_autogen/shader.frontier_hybrid.slang.h"
#endif
#include "../../../core/logger.h"
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <string_view>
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
 std::unique_ptr<Device::TemporalDenoiser> native;
 Device::DenoiseInputs guides{};
 SignalTexture specularDistance{};
#ifndef MGIP_FRONTIER_NRD
 BufferHandle filterHistory{};
#else
 FilterRt filter;
 FilterRt::Inputs inputs;
#endif
 Extent2D size,output{};
 PipelineHandle pipeline{};
 ShaderLibraryHandle library{};
 std::array<ArgumentLayoutHandle,3> layouts{};
 std::array<FrameSlot,3> slots{};
 std::array<SignalTexture,12> images{};
 std::array<BufferHandle,6> buffers{};
 uint64_t revision{}, geometryRevision{};
 std::vector<glm::mat4> submittedInstances;
 bool cacheStorage{}, momentStorage{}, temporalStorage{};
 unsigned reuseLobes{};
 float rayScale{1};
 uint32_t serial{},frame{},sampleFrame{};
 bool valid{},initialized{};
 float previousTime{};
 glm::vec2 previousJitter{};
 float gpuMean{};
 unsigned measurements{};
 glm::mat4 previousView{1},previousProjection{1};
 FrontierHybridSettings previous{};
 Queue* owner{};
 SubmissionToken latest{};

 State(Device& device,Extent2D extent):d(device),
#ifdef MGIP_FRONTIER_NRD
     filter(device),
#endif
     size(extent){}
 ~State(){
   if(latest.isValid() && !owner->isComplete(latest))owner->wait(latest);
   native.reset();
   for(auto& f:slots){
     for(auto t:{f.srv,f.uav,f.compact,f.sampler})if(!t.isNull())d.destroyArgumentTable(t);
     if(!f.timings.isNull())d.destroyQueryPool(f.timings);
     if(!f.graphTimings.isNull())d.destroyQueryPool(f.graphTimings);
     if(!f.previousInstances.isNull())d.destroyBuffer(f.previousInstances);
     if(!f.readback.isNull())d.destroyBuffer(f.readback);
   }
   if(!pipeline.isNull())d.destroyPipeline(pipeline);
   if(!library.isNull())d.destroyShaderLibrary(library);
   for(auto layout:layouts)if(!layout.isNull())d.destroyArgumentLayout(layout);
   if(!specularDistance.view.isNull())d.destroyTextureView(specularDistance.view);
   if(!specularDistance.image.isNull())d.destroyTexture(specularDistance.image);
   for(auto& t:images){
     if(!t.view.isNull())d.destroyTextureView(t.view);
     if(!t.image.isNull())d.destroyTexture(t.image);
   }
#ifndef MGIP_FRONTIER_NRD
   if(!filterHistory.isNull())d.destroyBuffer(filterHistory);
#endif
   for(auto b:buffers)if(!b.isNull())d.destroyBuffer(b);
 }
 void initialize(TextureFormat depth){
   if(!size.width || !size.height || size.width>16384 || size.height>16384)
     throw std::runtime_error("Unsupported Frontier HybridRT extent");
#ifdef DEMO_FRONTIER_METAL_HYBRID
   const char* overrideName = std::getenv("MGIP_FRONTIER_DENOISER");
   const std::string_view requested=overrideName?overrideName:"auto";
   if(!native && (requested=="auto" || requested=="metalfx"))
     native=d.createTemporalDenoiser(size,output,depth);
   if(!native && requested!="auto" &&
#ifdef MGIP_FRONTIER_NRD
      requested!="reblur"
#else
      requested!="bilateral"
#endif
   )throw std::runtime_error("Requested MGIP_FRONTIER_DENOISER is unavailable");
#endif
#ifdef MGIP_FRONTIER_NRD
   if(!native)filter.initialize(uint16_t(size.width),uint16_t(size.height));
#else
   const auto historyBytes=native?16ull:uint64_t(size.width)*size.height*48;
   if(historyBytes>UINT32_MAX)throw std::runtime_error("Frontier history exceeds 32-bit addressing");
   filterHistory=d.createBuffer({.size=historyBytes,.usage=B::storage,
       .allowArgumentTableBinding=true,.debugName="Frontier.MetalFilterHistory"});
#endif
   for(unsigned i=0;i<images.size();++i){
     auto format=i==4?TextureFormat::r32Sfloat:TextureFormat::rgba16Sfloat;
     auto& t=images[i];
     const auto dim=(native ? i==6 : i==8) ? output:size;
     auto usage=TextureUsageFlags::storage|TextureUsageFlags::sampled|TextureUsageFlags::transferSrc;
     if(native && i==6)usage=usage|TextureUsageFlags::colorAttachment;
     t.image=d.createTexture({.format=format,.usage=usage,
       .extent={dim.width,dim.height,1},.debugName="Frontier.HybridRT"});
     t.view=d.createTextureView({t.image,format});
     if(t.view.isNull())throw std::runtime_error("Frontier HybridRT texture allocation failed");
#ifdef MGIP_FRONTIER_NRD
     if(i>=1 && i<=7) inputs[signals[i-1]]=t;
#endif
   }
#ifdef DEMO_FRONTIER_METAL_HYBRID
   if(native){
     specularDistance.image=d.createTexture({.format=TextureFormat::r32Sfloat,
       .usage=TextureUsageFlags::storage|TextureUsageFlags::sampled,
       .extent={size.width,size.height,1},.debugName="Frontier.SpecularHitDistance"});
     specularDistance.view=d.createTextureView({specularDistance.image,TextureFormat::r32Sfloat});
     if(specularDistance.view.isNull())throw std::runtime_error("MetalFX distance allocation failed");
   }
#endif
   const uint64_t pixels=uint64_t(size.width)*size.height;
   const uint64_t tileCount=uint64_t((size.width+7)/8)*((size.height+7)/8);
   // Keep the reservoir ABI. Append moments and two 256K hash tables only on demand.
   const uint64_t stride=momentStorage?40:32;
   const bool temporal=!native && temporalStorage;
   const uint64_t persistent=pixels*stride+(cacheStorage?2ull*262144*16:0)
       +pixels*96*reuseLobes
       +(temporal?uint64_t(output.width)*output.height*16:0);
   if(persistent>UINT32_MAX)throw std::runtime_error("Frontier history exceeds 32-bit addressing");
   const uint64_t bytes[]={persistent,pixels*stride+512*16,momentStorage ? pixels*8+32 : tileCount*4,16,128,16};
   for(unsigned i=0;i<buffers.size();++i){
     auto usage=B::storage;
     if(i==3)usage=usage|B::indirect;
     if(i==4)usage=usage|B::transferSrc;
     buffers[i]=d.createBuffer({.size=bytes[i],.usage=usage,.allowIndirectArgument=i==3,
         .allowArgumentTableBinding=true,.debugName="Frontier.ReservoirTiles"});
   }
   std::vector<ArgumentBinding> bindings;
   for(uint32_t i=0;i<=15;++i){

     auto type=i==0?A::accelerationStructure:i==2 || (i>=10 && i<=14)?A::sampledTexture:A::storageBuffer;
     bindings.push_back({i,type,ShaderStage::compute});
   }
   bindings.push_back({16,A::sampledTexture,ShaderStage::compute,GPUGeometryMaterialDB::kMaxBindlessMaterialTextures,true});
   layouts[0]=d.createArgumentLayout({.bindings=bindings});
   bindings.clear();
   for(uint32_t i=0;i<numUavs;++i)bindings.push_back({i,(i<12 || i==17)?A::storageTexture:A::storageBuffer,ShaderStage::compute});
   layouts[1]=d.createArgumentLayout({.bindings=bindings});
   bindings={{0,A::sampler,ShaderStage::compute}};
   layouts[2]=d.createArgumentLayout({.bindings=bindings});
#ifdef DEMO_FRONTIER_METAL_HYBRID
   const PipelineBindingSchemaStorage schema{layouts,std::span<const RootBindingDesc>{}};
   library=d.createShaderLibrary({.format=ShaderIRFormat::metalLibrary,
       .data=std::as_bytes(std::span{frontier_hybrid_metallib}),.debugName="Frontier.HybridRT"});
   pipeline=d.createComputePipeline({.shaderStage={.stage=ShaderStage::compute,.library=library,.entryPoint="frontierHybridMain"},
       .bindingSchema=schema.view(),.threadgroupSize={8,8,1},.bindingABI=ComputeBindingABI::mscRootSignature});
#else
   const RootBindingDesc root{kPrimaryRootConstantsSlot,RootBindingKind::constants,ShaderStage::compute,sizeof(Constants),4u};
   const PipelineBindingSchemaStorage schema{layouts,std::span{&root,1}};
   library=d.createShaderLibrary({.format=ShaderIRFormat::spirv,.data=std::as_bytes(std::span{shader_frontier_hybrid_slang}),.debugName="Frontier.HybridRT"});
   pipeline=d.createComputePipeline({.shaderStage={.stage=ShaderStage::compute,.library=library,.entryPoint="frontierHybridMain"},
      .bindingSchema=schema.view(),.threadgroupSize={8,8,1}});
#endif
   for(auto& f:slots){
     f.srv=d.createArgumentTable({.layout=layouts[0]});
     f.uav=d.createArgumentTable({.layout=layouts[1]});
     f.compact=d.createArgumentTable({.layout=layouts[1]});
     f.sampler=d.createArgumentTable({.layout=layouts[2]});
     f.timings=d.createQueryPool(6);
     f.graphTimings=d.createQueryPool(2);
     f.readback=d.createBuffer({.size=128,.usage=B::transferDst,.memoryUsage=MemoryUsage::gpuToCpu});
     std::array<ArgumentWrite,numUavs> out{};
     for(unsigned i=0;i<out.size();++i){
       auto& w=out[i];w.binding=i; w.accessIntent=ArgumentAccessIntent::readWrite;
       if(i<12){w.type=A::storageTexture;w.textureView=images[i].view;}
#ifndef MGIP_FRONTIER_NRD
       else if(i==18){w.type=A::storageBuffer;w.buffer=filterHistory;}
#endif
       else if(i==17){
           w.type=A::storageTexture;
           w.textureView=native?specularDistance.view:images[4].view;
       }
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
   auto range=d.mapBufferRange(f.readback,{.size=128,.mode=BufferMapMode::read,.invalidateBeforeRead=true});
   if(!range.succeeded())throw std::runtime_error("HybridRT statistics readback failed");
   uint32_t counters[32];std::memcpy(counters,range.value.data,sizeof(counters));d.unmapBuffer(f.readback);
   const bool report=f.frame<8 || f.frame%120==0 || std::getenv("MGIP_FRONTIER_STATS");
   if(report)
     std::fprintf(stderr,"[FrontierRT] frame=%llu candidates=%u valid=%u temporal=%u rejected=%u shadow=%u diffuse=%u hits=%u spec=%u hits=%u tiles=%u cache_hits=%u cache_queries=%u refresh=%u reduced=%u disoccluded=%u moving=%u\n",
       static_cast<unsigned long long>(f.frame),counters[0],counters[1],counters[2],counters[3],counters[4],
       counters[5],counters[6],counters[7],counters[8],counters[9],counters[10],counters[11],counters[12],counters[13],counters[14],counters[15]);
   if(report)std::fprintf(stderr,"[FrontierPaths] attempted=%u eligible=%u compatible=%u visible=%u diffuse=%u specular=%u shadow_jobs=%u transmission_jobs=%u guided=%u guided_draws=%u traversal=%u cache_stable=%u deep=%u deep_selected=%u\n",
       counters[16],counters[17],counters[18],counters[19],counters[20],counters[21],counters[22],counters[23],counters[24],counters[25],counters[26],counters[27],counters[28],counters[29]);
   std::array<uint64_t,4> graph{};
   float graphMs=0;
   if(!f.graphTimings.isNull() && d.getQueryPoolResultsWithAvailability(f.graphTimings,0,graph)
      && graph[1] && graph[3] && graph[2]>graph[0]){
       graphMs=float(double(graph[2]-graph[0])*d.getTimestampPeriodNs()*1e-6);
       if(report)std::fprintf(stderr,"[FrontierGraph] gpu_ms=%.4f target=%.3f\n",graphMs,previous.frameBudgetMs);
   }
   std::array<uint64_t,12> ticks{};
   if((previous.resolutionBudgetMs>0 || previous.budgetMs>0 || report) && d.getQueryPoolResultsWithAvailability(f.timings,0,ticks)){
     double ms[5]{};
     for(int i=0;i<5;++i){
       if(!ticks[2*i+1] || !ticks[2*i+3] || ticks[2*i+2]<ticks[2*i])break;
       ms[i]=double(ticks[2*i+2]-ticks[2*i])*d.getTimestampPeriodNs()*1e-6;
       if(i==4 && previous.resolutionBudgetMs>0 && f.frame>=3){
          // Prefer reducing optional rays before lowering the pixel count.
          // A controller at its one-ray floor cannot meet a tighter budget.
          const float total=previous.frameBudgetMs>0 ? graphMs : float(ms[0]+ms[1]+ms[2]+ms[3]+ms[4]);
          const bool tuningRays=previous.adaptive && previous.budgetMs>0 &&
              rayScale>1.f/previous.samples+.001f && total>previous.resolutionBudgetMs*1.1f &&
              ms[0]+ms[1]+ms[2]>previous.budgetMs;
          if(tuningRays)measurements=0;
          if(total>0 && !tuningRays){
              gpuMean=measurements ? .8f*gpuMean+.2f*total : total;
              ++measurements;
          }
       }
       if(i==4 && previous.adaptive && previous.budgetMs>0){
          // Feedback is delayed by the submission ring. Limit change per completed frame.
          const float cost=float(ms[0]+ms[1]+ms[2]);
          if(cost>0 && f.frame>=3 && std::abs(cost-previous.budgetMs)>.05f*previous.budgetMs)
              rayScale=std::clamp(rayScale*std::clamp(previous.budgetMs/cost,.9f,1.1f),
                                       1.f/previous.samples,1.f);
       }
       if(i==4 && report)std::fprintf(stderr,"[FrontierRT] gpu_ms candidates=%.4f visibility_diffuse=%.4f ggx=%.4f denoise=%.4f composite=%.4f\n",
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
    const auto output=targets.hdrExtent();
    if(targets.getSceneColorHdrFormat()!=TextureFormat::rgba16Sfloat)
        throw std::runtime_error("Frontier HybridRT requires RGBA16F HDR");
    std::erase_if(retired,[](const auto& old){
        return !old->latest.isValid() || old->owner->isComplete(old->latest);
    });
    if(!state || state->temporalStorage!=settings.upscale || state->reuseLobes!=std::max(settings.pathReuse,unsigned(settings.guiding)) || state->output.width!=output.width || state->output.height!=output.height || state->cacheStorage!=settings.worldCache || state->momentStorage!=settings.adaptive || state->size.width!=extent.width || state->size.height!=extent.height){
        // A size change invalidates screen history, but the ray controller
        // has already exhausted the optional samples before dropping scale.
        const float carry=state && settings.frameBudgetMs>0 && state->previous==settings
            ? state->rayScale : 1.f;
        // Retire native scalers outside command recording. Releasing an old
        // MetalFX scaler while encoding its successor can invalidate GPU work.
        if(state && (!state->latest.isValid() || state->owner->isComplete(state->latest))){
            if(scalerPool.size()>=9){
                state->d.waitIdle();
                scalerPool.erase(scalerPool.begin());
            }
            if(state->native) scalerPool.push_back({state->size,state->output,std::move(state->native)});
            state.reset();
        }
        auto next=std::make_shared<State>(lighting.m_submission.getRHIDevice(),extent);
        next->output=output;
        next->rayScale=carry;
        next->reuseLobes=std::max(settings.pathReuse,unsigned(settings.guiding));
        for(auto it=scalerPool.begin();it!=scalerPool.end();++it){
            if(it->input.width==extent.width && it->input.height==extent.height &&
               it->output.width==output.width && it->output.height==output.height){
                next->native=std::move(it->value);
                scalerPool.erase(it);
                break;
            }
        }
        next->cacheStorage=settings.worldCache;next->momentStorage=settings.adaptive;
        next->temporalStorage=settings.upscale;
        next->initialize(targets.getSceneDepthFormat());
        if(state) retired.push_back(state);
        state=std::move(next);
    }
    lighting.m_policy.graphTimer=[weak=std::weak_ptr<State>(state)](uint32_t index){
        if(auto active=weak.lock()){
            auto& slot=active->slots.at(index);
            active->collect(slot);
            return slot.graphTimings;
        }
        return rhi::QueryPoolHandle{};
    };
    denoiser=state->native?"MTL4FXTemporalDenoisedScaler":filterName;
    const char* labels[]={"Frontier.CandidatesTemporal","Frontier.SpatialVisibility",
        "Frontier.DiffuseGI","Frontier.ReflectionTiles","Frontier.GGX",
#ifndef MGIP_FRONTIER_NRD
        state->native?"Frontier.MetalFX":"Frontier.MetalTemporalBilateral",
#else
        state->native?"Frontier.MetalFX":"Frontier.REBLUR",
#endif
        "Frontier.Composite"};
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
        node.declare(step,images,buffers,bool(state->native));
        node.record=[this,&lighting,step](const PassContext& context){
            if(step==Stage::candidates)prepare(lighting,context);
            auto& view=*state;
            if(unsigned(step)!=view.nextStage++)throw std::logic_error("Missing Frontier signal producer");
            hybrid::recordStage(step,context,lighting.m_sceneTargets.getSceneColorHdrImage(),settings.compact,
                {view.native.get(),view.guides,view.slots.at(context.frameIndex),view.constants,view.pipeline,view.size,view.output,view.initialized,
                 view.images,view.buffers,
#ifndef MGIP_FRONTIER_NRD
                 view.filterHistory
#else
                 view.filter,view.inputs
#endif
                });
            // The graphics queue published the VB2 scratch buffer as an SRV.
            // Release it here after its last reader. The next async clear cannot
            // transition from a state that includes PIXEL_SHADER_RESOURCE.
            if(step==Stage::composite && compactSurfaceSlot && compactSurfaceSlot->isValid()){
                const rhi::BufferBarrier release{*compactSurfaceSlot,rhi::ResourceState::ShaderRead,
                                                 rhi::ResourceState::General};
                context.commandBuffer->resourceBarrier({},std::span{&release,1});
            }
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
    auto& state=*pass.state;
    const uint32_t index=context.frameIndex;
    if(index>=std::size(state.slots))throw std::runtime_error("Frontier frame ring exceeds capacity");
    auto& f=state.slots[index];
    state.collect(f);
    // Hysteresis and cooldown cover delayed timestamps and scaler warm-up.
    if(cfg.resolutionBudgetMs>0 && cfg.view==0 && state.measurements>=8){
        const float ratio=cfg.resolutionBudgetMs/state.gpuMean;
        const float cap=std::max(.5f,resolutionLimit);
        // At small scales a nearest-step adjustment can round back to
        // the current size even when the graph is persistently over budget.
        // Reserve headroom for the next full step before stepping up.
        const float step=1.f/16.f;
        const float growth=1.f+step/resolutionScale;
        const bool over=ratio<(cfg.frameBudgetMs>0 ? .98f : .9f);
        if(over || ratio>std::max(1.2f,growth*growth*1.05f)){
            const float next=resolutionScale*std::clamp(std::sqrt(ratio),.8f,1.15f);
            float quantized=std::round(next/step)*step;
            if(over)quantized=std::min(quantized,resolutionScale-step);
            resolutionScale=std::clamp(quantized,.5f,cap);
        }
        state.measurements=0;
    }
    auto& scene=m_rays->scene;
    auto& db=scene.geometryMaterialDB;
    const auto textures=db.getBindlessTextureViews();
    if(textures.size()>db.kMaxBindlessMaterialTextures)
        throw std::runtime_error("Frontier material texture capacity exceeded");
    const auto& params=*context.params;
    const auto& camera=*params.cameraUniforms;
    const auto& sun=params.lightSettings;
    const auto& options=params.debugOptions;
    glm::mat4 projection=camera.projection;
    if(options.frontierUpscale){
        // Undo only the jitter terms. Inverting a large world-space view can
        // otherwise turn camera translation into a spurious projection cut.
        const int column=std::abs(projection[3][3])>.5f ? 3 : 2;
        projection[column][0]+=2.f*options.frontierJitterX/extent.width;
        projection[column][1]-=2.f*options.frontierJitterY/extent.height;
    }
    if(options.enableIBL && !m_peerLighting.getIBLEnvironmentLoaded())
        throw std::runtime_error("HybridRT HDR environment unavailable");
    const glm::vec3 forward{-camera.view[0][2],-camera.view[1][2],-camera.view[2][2]};
    const auto points=m_peerLighting.getActivePointLightCount();
    const auto spots=m_lightingFeature.lightResources.getActiveSpotLightCount();
    Constants pc{};
    pc.position=glm::vec4(glm::vec3(camera.cameraPosition),0);
    // Hybrid has no primary ray generator. Reuse its free camera fields
    // for the previous clip W row and previous clip XYW of today's eye.
    const auto& prevVP=camera.prevUnjitteredViewProjection;
    const glm::vec4 prevEye=prevVP*glm::vec4(glm::vec3(camera.cameraPosition),1);
    pc.forward=glm::vec4(forward,prevEye.w);
    pc.right=glm::transpose(prevVP)[3];
    pc.sun=glm::vec4(glm::dot(sun.direction,sun.direction)>0?glm::normalize(-sun.direction):glm::vec3(0,1,0),1);
    pc.color=glm::vec4(sun.color,float(textures.size()));
    pc.params0={0,0,float((cfg.restir?1:0)|(cfg.compact?2:0)|(cfg.lightTree?1024:0)|(cfg.pathReuse<<11)|(cfg.guiding?32768:0)|(cfg.wavefront?65536:0)|
        (cfg.objectMotion?64:0)|(cfg.adaptive && cfg.compact && (cfg.samples>1 || cfg.wavefront)?32:0)|(cfg.worldCache?4:0)|(cfg.adaptive?8:0)|(scene.lastUpdate.revision!=state.geometryRevision?16:0)),
        float(options.frontierAov ? 16u + options.frontierAov : cfg.view)};
    pc.params1={cfg.maxDistance,cfg.bias,options.referenceSkyYaw,options.enableIBL?options.iblIntensity:0.f};
    pc.extent={float(extent.width),float(extent.height),prevEye.x,prevEye.y};
    pc.params2={float(points),float(spots),float(cfg.samples),float(cfg.bounces)};
    pc.inverse=camera.inverseViewProjection;
    uint64_t key=scene.topology;
    auto mix=[&](uint64_t x){key=(key^x)*1099511628211ull;};
    // Rigid refits retain motion history. Known single revisions permit local cache invalidation.
    const bool compactSurface=options.frontierCompact && compactSurfaceSlot && compactSurfaceSlot->isValid();
    mix(compactSurface);
    mix(cfg.objectMotion?scene.materialRevision:scene.lastUpdate.revision);mix(m_peerLighting.getLightContentKey());
    for(unsigned j=0;j<4;++j){
        mix(std::bit_cast<uint32_t>(pc.sun[j]));
        mix(std::bit_cast<uint32_t>(pc.color[j]));
        mix(std::bit_cast<uint32_t>(pc.params1[j]));
    }
    auto integrator=cfg;
    integrator.view=(state.native || options.frontierUpscale) && (cfg.view==12 || cfg.view==13) ? cfg.view : 0;
    const char* reason=!state.initialized ? "new-view-or-size" :
        !state.valid ? "submission" :
        key!=state.revision ? "scene-or-light" :
        pass.cameraCut!=state.serial ? "camera-cut" :
        integrator!=state.previous ? "integrator" :
        !glm::all(glm::lessThan(glm::abs(projection[0]-state.previousProjection[0]),glm::vec4(.0001f))) ||
        !glm::all(glm::lessThan(glm::abs(projection[1]-state.previousProjection[1]),glm::vec4(.0001f))) ||
        !glm::all(glm::lessThan(glm::abs(projection[2]-state.previousProjection[2]),glm::vec4(.0001f))) ||
        !glm::all(glm::lessThan(glm::abs(projection[3]-state.previousProjection[3]),glm::vec4(.0001f))) ? "projection" :
        glm::dot(glm::vec3(state.previousView[0][2],state.previousView[1][2],state.previousView[2][2]),-forward)<.8f ||
        glm::length(glm::vec3(glm::inverse(state.previousView)[3])-glm::vec3(camera.cameraPosition))>5.f ?
        "camera-jump" : nullptr;
    const bool reset=reason!=nullptr;
    // RNG and denoiser phase belong to the active integration history.
    // Keep the submission counter and resource retirement timeline monotonic.
    const uint32_t sampleFrame=reset ? 0u : state.sampleFrame;
    pc.params0.y=float(sampleFrame&0xffffff);
    if(reset){
        if(state.initialized)state.rayScale=1;
        state.measurements=0;
    }
    if(options.frontierUpscale && !state.native)pc.params0.z+=512.f;
    const glm::vec2 jitter(options.frontierJitterX,options.frontierJitterY);
    state.guides.jitterX=jitter.x;
    state.guides.jitterY=jitter.y;
    if(std::getenv("MGIP_FRONTIER_STATS"))
        std::fprintf(stderr,"[FrontierRT] render=%ux%u output=%ux%u jitter=%.5f,%.5f resolution=%.4f tree=%u reuse=%u\n",
            extent.width,extent.height,state.output.width,state.output.height,jitter.x,jitter.y,resolutionScale,unsigned(cfg.lightTree),cfg.pathReuse);
    pc.params3={reset?0.f:1.f,float(db.getEmissiveLightCount()),lighting.getDDGIConfig().rtSunAngularRadius,state.rayScale};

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
    // Snapshot only on geometry revisions. The per-slot buffer cannot be
    // overwritten until collect() has observed completion of its last use.
    const auto instances=scene.asManager.instances();
    const bool changed=state.geometryRevision!=scene.lastUpdate.revision;
    const bool dynamic=cfg.objectMotion && changed && !reset && state.submittedInstances.size()==instances.size();
    const size_t matrices=dynamic?instances.size()+2:1;
    if(f.poseCapacity<matrices){
        auto next=device.createBuffer({.size=matrices*sizeof(glm::mat4),
            .usage=B::storage|B::shaderDeviceAddress,.memoryUsage=MemoryUsage::cpuToGpu,
            .allowGpuAddress=true,.allowArgumentTableBinding=true,
            .debugName="Frontier.PreviousInstances",.structuredElementStride=sizeof(glm::vec4)});
        if(next.isNull())throw std::runtime_error("Cannot allocate reflection motion history");
        if(!f.previousInstances.isNull())device.destroyBuffer(f.previousInstances);
        f.previousInstances=next;
        f.poseCapacity=matrices;
    }
    if(dynamic){
        auto* bytes=static_cast<std::byte*>(device.mapBuffer(f.previousInstances));
        if(!bytes)throw std::runtime_error("Cannot map reflection motion history");
        std::memcpy(bytes,glm::value_ptr(prevVP),sizeof(glm::mat4));
        if(cfg.worldCache && scene.lastUpdate.hasDirtyBounds && state.geometryRevision+1==scene.lastUpdate.revision){
            const glm::vec4 bounds[]{glm::vec4(scene.lastUpdate.dirtyMin-2.f,0),
                                     glm::vec4(scene.lastUpdate.dirtyMax+2.f,0)};
            std::memcpy(bytes+sizeof(glm::mat4),bounds,sizeof(bounds));
            pc.params0.z+=16384.f;
        }
        std::memcpy(bytes+2*sizeof(glm::mat4),state.submittedInstances.data(),instances.size()*sizeof(glm::mat4));
        device.unmapBuffer(f.previousInstances);
        pc.params0.z+=128.f;
        if(scene.lastUpdate.blasBuilds || scene.lastUpdate.blasRefits)pc.params0.z+=256.f;
    }
    std::vector<glm::mat4> newInstances;
    if(cfg.objectMotion && (changed || reset)){
        newInstances.reserve(instances.size());
        for(const auto& instance:instances)newInstances.push_back(glm::make_mat4(instance.transform));
    }
    buffer(8,f.previousInstances);
    buffer(15,compactSurface ? *compactSurfaceSlot : lighting.getRTGeometryVertexArena());
    if(compactSurface)pc.params0.z+=8192.f;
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

    if(state.native){
        auto& g=state.guides;
        g.color=state.images[7].image;
        g.depth=m_sceneTargets.getSceneDepthImage();
        g.motion=state.images[5].image;
        g.normal=state.images[3].image;
        g.roughness=state.images[4].image;
        g.diffuse=state.images[1].image;
        g.specular=state.images[2].image;
        g.output=state.images[6].image;
        g.jitterX=options.frontierJitterX;
        g.jitterY=options.frontierJitterY;
        g.specularDistance=state.specularDistance.image;
        g.reset=reset;
        std::memcpy(g.view,glm::value_ptr(camera.view),sizeof(g.view));
        std::memcpy(g.projection,glm::value_ptr(projection),sizeof(g.projection));
    }
#ifdef MGIP_FRONTIER_NRD
    else {
        nrd::CommonSettings settings{};
        for(int axis=0;axis<2;++axis){
            settings.cameraJitter[axis]=-jitter[axis];
            settings.cameraJitterPrev[axis]=reset?-jitter[axis]:-state.previousJitter[axis];
        }
        settings.resourceSize[0]=settings.resourceSizePrev[0]=settings.rectSize[0]=settings.rectSizePrev[0]=uint16_t(extent.width);
        settings.resourceSize[1]=settings.resourceSizePrev[1]=settings.rectSize[1]=settings.rectSizePrev[1]=uint16_t(extent.height);
        settings.frameIndex=sampleFrame;
        // Offline warmup reuses the same scene time. Keep the host's fixed 60 Hz step.
        const float dt=params.timeSeconds-state.previousTime;
        settings.timeDeltaBetweenFrames=!reset && dt>0 ? dt*1000.f : 1000.f/60.f;
        settings.accumulationMode=reset?nrd::AccumulationMode::CLEAR_AND_RESTART:nrd::AccumulationMode::CONTINUE;
        std::memcpy(settings.worldToViewMatrix,glm::value_ptr(camera.view),64);
        std::memcpy(settings.viewToClipMatrix,glm::value_ptr(projection),64);
        std::memcpy(settings.worldToViewMatrixPrev,glm::value_ptr(reset?camera.view:state.previousView),64);
        std::memcpy(settings.viewToClipMatrixPrev,glm::value_ptr(reset?projection:state.previousProjection),64);
        for(auto& [_,texture]:state.inputs)texture.state=S::ShaderWrite;
        state.filter.prepare(settings,state.inputs,index);
    }
#endif
    lighting.m_policy.onSubmission=[&state,&f,key,sampleFrame,poses=std::move(newInstances),geometry=scene.lastUpdate.revision,time=params.timeSeconds,serial=pass.cameraCut,integrator,view=camera.view,projection,jitter]
        (Queue& q,SubmissionToken token) mutable {
#ifdef MGIP_FRONTIER_NRD
        if(!state.native)state.filter.finish(q,token);
#endif
        state.valid=token.isValid();
        if(!state.valid)return;
        if(!poses.empty())state.submittedInstances=std::move(poses);
        state.initialized=true;
        state.latest=f.token=token;state.owner=&q;
        state.previousTime=time;state.revision=key;state.geometryRevision=geometry;state.serial=serial;state.previous=integrator;
        state.previousJitter=jitter;state.previousView=view;state.previousProjection=projection;
        state.sampleFrame=sampleFrame+1;
        f.frame=state.frame++;
    };
    if(reset || state.frame<8 || std::getenv("MGIP_FRONTIER_STATS"))std::fprintf(stderr,"[FrontierRT] frame=%u extent=%ux%u reset=%d reason=%s lights=%u/%u/%u restir=%d compact=%d motion=%d cache=%d adaptive=%d scale=%.3f denoiser=%s dispatches=%u\n",
        state.frame,extent.width,extent.height,int(reset),reason?reason:"continue",points,spots,db.getEmissiveLightCount(),int(cfg.restir),int(cfg.compact),int(cfg.objectMotion),int(cfg.worldCache),int(cfg.adaptive),state.rayScale,denoiser,
#ifdef MGIP_FRONTIER_NRD
        state.native?1u:state.filter.dispatchCount());
#else
        1u);
#endif
    scene.asManager.bindResidency(*context.commandBuffer);
    state.constants=pc;
    state.nextStage=0;
}
}

#endif
