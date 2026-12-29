#include "FrontierHybridFeature.h"
#if !defined(MGIP_FRONTIER_NRD) && !defined(DEMO_FRONTIER_METAL_HYBRID)
namespace demo {
bool FrontierHybridFeature::available() noexcept { return false; }
void FrontierHybridFeature::deactivate() {}
void FrontierHybridFeature::shutdown() {}
void FrontierHybridFeature::schedule(PassExecutor&, IndirectLighting&) {
    throw std::runtime_error("Frontier HybridRT requires the official NRD SDK");
}
}
#else
#include "../../frame/FrameOperations.h"
#include "HybridStageBindings.h"
#include "../../../../shaders/frontier_wave_layout.h"
#include "../../../../shaders/frontier_cache_layout.h"
#include "../../../../shaders/frontier_guide_layout.h"
#include "../Surface/GBufferPass.h"
#ifdef DEMO_FRONTIER_METAL_HYBRID
#include "_autogen/frontier_hybrid.metallib.h"
#include "_autogen/frontier_surface.metallib.h"
#include "_autogen/frontier_wave.metallib.h"
#include "_autogen/frontier_rays.metallib.h"
#include "_autogen/frontier_temporal.metallib.h"
#include "_autogen/frontier_spatial.metallib.h"
#include "_autogen/frontier_validate.metallib.h"
#include "_autogen/frontier_opaque_wave.metallib.h"
#include "_autogen/frontier_opaque_rays.metallib.h"
#include "_autogen/frontier_opaque_temporal.metallib.h"
#include "_autogen/frontier_opaque_spatial.metallib.h"
#include "_autogen/frontier_opaque_validate.metallib.h"
#include "_autogen/frontier_resident_wave.metallib.h"
#include "_autogen/frontier_resident_temporal.metallib.h"
#include "_autogen/frontier_resident_spatial.metallib.h"
#include "_autogen/frontier_resident_validate.metallib.h"
#else
#include "_autogen/shader.frontier_hybrid.slang.h"
#endif
#include "../../../core/logger.h"
#include <algorithm>
#include <chrono>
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

// Program layouts and PSOs do not depend on the viewport. A resize can
// keep the old frame in flight while the new state uses the same programs.
namespace {
struct HybridPrograms {
 Device& d;
 struct Program {
   ShaderLibraryHandle library{};
   PipelineHandle pipeline{};
 };
 struct Selection {
   bool opaque{}, wave{}, reuse{}, residentNoEmitters{};
   bool operator==(const Selection&) const = default;
 };
 std::array<ArgumentLayoutHandle,3> layouts{};
 // Previous frames can still reference their programs after a scene change.
 // The common surface kernel is shared, including when only inline RT runs.
 std::array<Program,HybridKernels::count> standard{}, simple{}, resident{};
 HybridKernels active{};
 Selection selected{};
#ifdef DEMO_FRONTIER_METAL_HYBRID
 const bool unified=std::getenv("MGIP_FRONTIER_UNIFIED_KERNEL")!=nullptr;
#endif
 explicit HybridPrograms(Device& device):d(device){}
 HybridPrograms(const HybridPrograms&)=delete;
 HybridPrograms& operator=(const HybridPrograms&)=delete;
 ~HybridPrograms(){
   for(const auto* family:{&standard,&simple,&resident}){
     for(const auto& program:*family){
       if(!program.pipeline.isNull())d.destroyPipeline(program.pipeline);
       if(!program.library.isNull())d.destroyShaderLibrary(program.library);
     }
   }
   for(auto layout:layouts)if(!layout.isNull())d.destroyArgumentLayout(layout);
 }
 void initialize(){
   std::vector<ArgumentBinding> bindings;
   for(uint32_t i=0;i<=15;++i){

     auto type=i==0?A::accelerationStructure:i==2 || (i>=10 && i<=14)?A::sampledTexture:A::storageBuffer;
     bindings.push_back({i,type,ShaderStage::compute});
   }
   bindings.push_back({16,A::sampledTexture,ShaderStage::compute,GPUGeometryMaterialDB::kMaxBindlessMaterialTextures,true});
   layouts[0]=d.createArgumentLayout({.bindings=bindings});
   bindings.clear();
   for(uint32_t i=0;i<numUavs;++i)bindings.push_back({i,(i<12 || (i==17 && i+1<numUavs))?A::storageTexture:A::storageBuffer,ShaderStage::compute});
   layouts[1]=d.createArgumentLayout({.bindings=bindings});
   bindings={{0,A::sampler,ShaderStage::compute}};
   layouts[2]=d.createArgumentLayout({.bindings=bindings});
#ifndef DEMO_FRONTIER_METAL_HYBRID
   (void)select({});
#endif
 }
 const HybridKernels& select(Selection requested){
#ifdef DEMO_FRONTIER_METAL_HYBRID
   if(unified)requested={};
   if(!requested.wave && !requested.reuse)requested.opaque=false;
   if(!requested.opaque)requested.residentNoEmitters=false;
#else
   requested={};
#endif
   if(selected==requested && !active.handles[HybridKernels::common].isNull())return active;
   HybridKernels kernels{};
   unsigned created=0;
#ifdef DEMO_FRONTIER_METAL_HYBRID
   kernels.singleEntry=unified;
   const PipelineBindingSchemaStorage schema{layouts,std::span<const RootBindingDesc>{}};
   auto load=[&](unsigned id,auto& family,const auto& bytes){
       auto& program=family[id];
       const auto start=std::chrono::steady_clock::now();
       if(program.library.isNull()){
           program.library=d.createShaderLibrary({.format=ShaderIRFormat::metalLibrary,
               .data=std::as_bytes(std::span{bytes}),.debugName="Frontier.HybridRT"});
       }
       if(program.pipeline.isNull()){
           program.pipeline=d.createComputePipeline({.shaderStage={.stage=ShaderStage::compute,
               .library=program.library,.entryPoint="frontierHybridMain"},.bindingSchema=schema.view(),
               .threadgroupSize={8,8,1},.bindingABI=ComputeBindingABI::mscRootSignature});
           ++created;
           if(std::getenv("MGIP_FRONTIER_STATS")){
               const auto now=std::chrono::steady_clock::now();
               const auto ms=std::chrono::duration<double,std::milli>(now-start).count();
               std::fprintf(stderr,"[FrontierProgramBuild] id=%u host_ms=%.6f\n",id,ms);
           }
       }
       kernels.handles[id]=program.pipeline;
   };
   if(unified)load(HybridKernels::common,standard,frontier_hybrid_metallib);
   else load(HybridKernels::common,standard,frontier_surface_metallib);
   auto shade=[&](unsigned id,const auto& general,const auto& opaque,const auto& noEmitters){
       if(requested.residentNoEmitters)load(id,resident,noEmitters);
       else if(requested.opaque)load(id,simple,opaque);
       else load(id,standard,general);
   };
   if(requested.wave){
       shade(HybridKernels::wave,frontier_wave_metallib,frontier_opaque_wave_metallib,frontier_resident_wave_metallib);
       if(requested.opaque)load(HybridKernels::rays,simple,frontier_opaque_rays_metallib);
       else load(HybridKernels::rays,standard,frontier_rays_metallib);
   }
   if(requested.reuse){
       shade(HybridKernels::temporal,frontier_temporal_metallib,frontier_opaque_temporal_metallib,frontier_resident_temporal_metallib);
       shade(HybridKernels::spatial,frontier_spatial_metallib,frontier_opaque_spatial_metallib,frontier_resident_spatial_metallib);
       shade(HybridKernels::validate,frontier_validate_metallib,frontier_opaque_validate_metallib,frontier_resident_validate_metallib);
   }
#else
   auto& library=standard[HybridKernels::common].library;
   auto& pipeline=standard[HybridKernels::common].pipeline;
   const RootBindingDesc root{kPrimaryRootConstantsSlot,RootBindingKind::constants,ShaderStage::compute,sizeof(Constants),4u};
   const PipelineBindingSchemaStorage schema{layouts,std::span{&root,1}};
   library=d.createShaderLibrary({.format=ShaderIRFormat::spirv,.data=std::as_bytes(std::span{shader_frontier_hybrid_slang}),.debugName="Frontier.HybridRT"});
   pipeline=d.createComputePipeline({.shaderStage={.stage=ShaderStage::compute,.library=library,.entryPoint="frontierHybridMain"},
      .bindingSchema=schema.view(),.threadgroupSize={8,8,1}});
   kernels.handles[HybridKernels::common]=pipeline;
   ++created;
#endif
   if(std::getenv("MGIP_FRONTIER_STATS")){
       unsigned bound=0;
       for(auto h:kernels.handles)bound+=unsigned(!h.isNull());
       std::fprintf(stderr,"[FrontierKernels] programs=%u\n",bound);
       std::fprintf(stderr,"[FrontierTransport] simple_opaque=%u\n",unsigned(requested.opaque));
       std::fprintf(stderr,"[FrontierLighting] resident_no_emitters=%u\n",unsigned(requested.residentNoEmitters));
       std::fprintf(stderr,"[FrontierPrograms] created=%u wave=%u reuse=%u unified=%u\n",
           created,unsigned(requested.wave),unsigned(requested.reuse),unsigned(kernels.singleEntry));
   }
   selected=requested;
   active=kernels;
   return active;
 }
};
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
 std::shared_ptr<HybridPrograms> programs;
 HybridKernels kernels{};
 std::array<FrameSlot,3> slots{};
 std::array<SignalTexture,12> images{};
 std::array<BufferHandle,6> buffers{};
 uint64_t revision{}, worldRevision{}, geometryRevision{};
 std::vector<glm::mat4> submittedInstances;
 bool cacheStorage{}, momentStorage{}, temporalStorage{};
 uint32_t waveCapacity{},cacheSlots{};
 bool denoise{true};
 unsigned reuseLobes{},pathCount{};
 bool guideStorage{};
 float rayScale{1};
 uint32_t serial{},frame{},sampleFrame{};
 bool valid{},initialized{};
 float previousTime{};
 glm::vec2 previousJitter{};
 FrontierBudget* controller{};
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
   if(denoise && !native && (requested=="auto" || requested=="metalfx"))
     native=d.createTemporalDenoiser(size,output,depth);
   if(denoise && !native && requested!="auto" &&
#ifdef MGIP_FRONTIER_NRD
      requested!="reblur"
#else
      requested!="bilateral"
#endif
   )throw std::runtime_error("Requested MGIP_FRONTIER_DENOISER is unavailable");
#endif
#ifdef MGIP_FRONTIER_NRD
   if(denoise && !native)filter.initialize(uint16_t(size.width),uint16_t(size.height));
#else
   const auto historyBytes=native || !denoise?16ull:uint64_t(size.width)*size.height*48;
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
   // Keep the reservoir ABI. Append moments and both cache generations on demand.
   const uint64_t stride=momentStorage?40:32;
   const bool temporal=!native && temporalStorage;
   const uint64_t persistent=pixels*stride+(2ull*cacheSlots*frontier_cache::cellBytes)
       +pixels*(96*pathCount+112*unsigned(pathCount!=0))
       +(guideStorage?2ull*frontier_guide::guideSlots*frontier_guide::guideBytes:0)
       +(temporal?uint64_t(output.width)*output.height*16:0)
       +(native && size.width==output.width && size.height==output.height ? pixels*48 : 0);
   if(persistent>UINT32_MAX)throw std::runtime_error("Frontier history exceeds 32-bit addressing");
   const uint64_t waveStorage=waveCapacity ? frontier_wave::waveBytes(waveCapacity) : 0;
   const uint64_t queueStorage=std::max<uint64_t>(waveStorage,
       (momentStorage || waveCapacity) ? pixels*8+32 : tileCount*4);
   const uint64_t candidateBytes=pixels*stride+std::max<uint64_t>(512*16,cacheStorage ? 32*pixels:0)
       +(guideStorage?uint64_t(frontier_guide::guideTrials)*frontier_guide::guideTrialBytes:0);
   if(queueStorage>UINT32_MAX || candidateBytes>UINT32_MAX)
       throw std::runtime_error("Frontier queue exceeds 32-bit addressing");
   const uint64_t bytes[]={persistent,candidateBytes,queueStorage,frontier_wave::waveArgumentBytes,frontier_wave::waveMetricsBytes,16};
   constexpr const char* bufferNames[]={"Frontier.History","Frontier.Queue.Candidates",
       "Frontier.Queue.Work","Frontier.Queue.Arguments","Frontier.Queue.Metrics","Frontier.Queue.Padding"};
   static_assert(std::size(bufferNames)==std::size(bytes));
   for(unsigned i=0;i<buffers.size();++i){
     auto usage=B::storage;
     if(i==3)usage=usage|B::indirect;
     if(i==4)usage=usage|B::transferSrc;
     buffers[i]=d.createBuffer({.size=bytes[i],.usage=usage,.allowIndirectArgument=i==3,
         .allowArgumentTableBinding=true,.debugName=bufferNames[i]});
   }
   if(!programs){
       programs=std::make_shared<HybridPrograms>(d);
       programs->initialize();
   }
   const auto& layouts=programs->layouts;
   for(auto& f:slots){
     f.srv=d.createArgumentTable({.layout=layouts[0]});
     f.uav=d.createArgumentTable({.layout=layouts[1]});
     f.compact=d.createArgumentTable({.layout=layouts[1]});
     f.sampler=d.createArgumentTable({.layout=layouts[2]});
     f.timings=d.createQueryPool(6);
     f.graphTimings=d.createQueryPool(2);
     f.readback=d.createBuffer({.size=frontier_wave::waveMetricsBytes,.usage=B::transferDst,.memoryUsage=MemoryUsage::gpuToCpu,.debugName="Frontier.Queue.Readback"});
     std::array<ArgumentWrite,numUavs-1> out{};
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
 // Drain completed slots in submission order before dropping a viewport.
 // A retired viewport can contribute to telemetry, never to feedback.
 void drain(bool final=false){
   if(!std::getenv("MGIP_FRONTIER_STATS") && !std::getenv("MGIP_FRONTIER_SOAK"))return;
   std::array<FrameSlot*,3> order{&slots[0],&slots[1],&slots[2]};
   std::sort(order.begin(),order.end(),[](auto a,auto b){return a->graphFrame<b->graphFrame;});
   for(auto* slot:order)collect(*slot,!final);
 }
 bool retire(){
   if(latest.isValid() && !owner->isComplete(latest))return false;
   drain();
   return true;
 }
 void collect(FrameSlot& f,bool retiring=false){
   if(!f.token.isValid())return;
   if(!owner->isComplete(f.token))throw std::logic_error("HybridRT slot reused before GPU completion");
   auto range=d.mapBufferRange(f.readback,{.size=frontier_wave::waveMetricsBytes,.mode=BufferMapMode::read,.invalidateBeforeRead=true});
   if(!range.succeeded())throw std::runtime_error("HybridRT statistics readback failed");
   uint32_t counters[frontier_wave::waveMetricsBytes/4];std::memcpy(counters,range.value.data,sizeof(counters));d.unmapBuffer(f.readback);
   const bool soak=std::getenv("MGIP_FRONTIER_SOAK")!=nullptr;
   const bool report=f.frame<8 || f.frame%120==0 || std::getenv("MGIP_FRONTIER_STATS");
   constexpr unsigned energy=frontier_wave::closureCounters;
   static_assert(energy>=frontier_wave::budgetCounters+22 && (energy+9)*4<=frontier_wave::waveMetricsBytes);
   if(report && (counters[energy] || counters[energy+1])){
       const auto* c=counters+energy;
       std::fprintf(stderr,"[FrontierClosure] frame=%llu hits=%u misses=%u terms=%u,%u,%u,%u,%u invalid=%u maximum=%.10g\n",
           static_cast<unsigned long long>(f.frame),c[0],c[1],c[2],c[3],c[4],c[5],c[6],c[7],std::bit_cast<float>(c[8]));
   }
   if(report)
     std::fprintf(stderr,"[FrontierRT] frame=%llu candidates=%u valid=%u temporal=%u rejected=%u shadow=%u diffuse=%u hits=%u spec=%u hits=%u tiles=%u cache_hits=%u cache_queries=%u refresh=%u reduced=%u disoccluded=%u moving=%u\n",
       static_cast<unsigned long long>(f.frame),counters[0],counters[1],counters[2],counters[3],counters[4],
       counters[5],counters[6],counters[7],counters[8],counters[9],counters[10],counters[11],counters[12],counters[13],counters[14],counters[15]);
   if(report)std::fprintf(stderr,"[FrontierPaths] attempted=%u eligible=%u compatible=%u visible=%u diffuse=%u specular=%u shadow_jobs=%u transmission_jobs=%u guided=%u guided_draws=%u traversal=%u cache_stable=%u deep=%u deep_selected=%u\n",
       counters[16],counters[17],counters[18],counters[19],counters[20],counters[21],counters[22],counters[23],counters[24],counters[25],counters[26],counters[27],counters[28],counters[29]);
   if(report){
       static_assert((frontier_cache::cellCounters+19)*4<=frontier_wave::waveMetricsBytes);
       auto* rays=counters+frontier_cache::cellCounters+15;
       if(rays[0]+rays[1]+rays[2]+rays[3]!=counters[5]+counters[7])
           throw std::runtime_error("Frontier bounce counters do not match traversal");
       std::fprintf(stderr,"[FrontierRays] frame=%llu first=%u second=%u third=%u fourth=%u shadow=%u\n",
           static_cast<unsigned long long>(f.frame),rays[0],rays[1],rays[2],rays[3],counters[4]);
   }
   if(cacheSlots){
       static_assert((frontier_cache::cellCounters+15)*4<=frontier_wave::waveMetricsBytes);
       const auto* v=counters+frontier_cache::cellCounters;
       if(report)std::fprintf(stderr,"[FrontierCache] frame=%llu slots=%u bytes=%u scratch=%llu empty=%u collision=%u bounds=%u nominated=%u evicted=%u invalidated=%u stored=%u errors=%u near=%u middle=%u far=%u refresh=%u retained=%u expired=%u dirty=%u\n",
           static_cast<unsigned long long>(f.frame),cacheSlots,2*cacheSlots*frontier_cache::cellBytes,
           static_cast<unsigned long long>(size.width)*size.height*32,v[0],v[1],v[2],v[3],v[4],v[5],
           v[6],v[7],v[8],v[9],v[10],v[11],v[12],v[13],v[14]);
       if(v[7] || v[5]!=v[13]+v[14] || v[5]+v[12]>cacheSlots || v[6]>v[3] || v[8]+v[9]+v[10]!=counters[10] ||
          v[0]+v[1]+v[2]+v[11]+counters[10]!=counters[11])
           throw std::runtime_error("Invalid Frontier radiance cache publication");
   }
   if(guideStorage){
       static_assert((frontier_guide::guideCounters+24)*4<=frontier_wave::waveMetricsBytes);
       const auto* g=counters+frontier_guide::guideCounters;
       if(report)std::fprintf(stderr,"[FrontierGuide] frame=%llu train0=%u train1=%u train2=%u train3=%u active0=%u active1=%u active2=%u active3=%u accepted=%u collisions=%u stored=%u retained=%u expired=%u errors=%u quantized_peak=%u excluded_cached=%u queries=%u reset=%u missing=%u cold=%u draw0=%u draw1=%u draw2=%u draw3=%u\n",
           static_cast<unsigned long long>(f.frame),g[0],g[1],g[2],g[3],g[4],g[5],g[6],g[7],g[8],g[9],g[10],
           g[11],g[12],g[13],g[14],g[15],g[16],g[17],g[18],g[19],g[20],g[21],g[22],g[23]);
       if(g[13] || g[0]+g[1]+g[2]+g[3]!=g[8]+g[9] || g[10]>g[8] ||
          g[4]+g[5]+g[6]+g[7]!=counters[24] || g[20]+g[21]+g[22]+g[23]!=counters[25] ||
          counters[24]+g[17]+g[18]+g[19]!=g[16] || counters[25]>counters[24])
           throw std::runtime_error("Frontier path guiding accounting mismatch");
   }
   if(report && counters[252])std::fprintf(stderr,"[FrontierTerminal] frame=%llu visibility=%u lit=%u\n",
       static_cast<unsigned long long>(f.frame),counters[252],counters[253]);
   if(pathCount){
       const auto* v=counters+211;
       if(report)std::fprintf(stderr,"[FrontierReuse] frame=%llu initial=%u temporal=%u spatial=%u validated=%u reset=%u motion=%u deformation=%u outside=%u instance=%u normal=%u depth=%u mismatch=%u resolved=%u age=%u rays=%u shadows=%u\n",
           static_cast<unsigned long long>(f.frame),v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],v[8],v[9],v[10],v[11],v[12],v[13],v[14],v[15]);
       const auto* m=counters+227;
       if(report)std::fprintf(stderr,"[FrontierShift] frame=%llu pairs=%u forward=%u reverse=%u blocked=%u invalid=%u unsupported=%u terminated=%u glass=%u sharp=%u emitter=%u selected=%u depth0=%u depth1=%u depth2=%u depth3=%u glass_failed=%u sharp_failed=%u emitter_failed=%u changed_prefix=%u partial=%u fresh=%u fallback0=%u fallback1=%u fallback2=%u fallback3=%u\n",
           static_cast<unsigned long long>(f.frame),m[0],m[1],m[2],m[3],m[4],m[5],m[6],m[7],m[8],m[9],m[10],
           m[11],m[12],m[13],m[14],m[15],m[16],m[17],m[18],m[19],m[20],m[21],m[22],m[23],m[24]);
       if(m[1]+m[2]+m[3]+m[4]+m[5]+m[6]!=2*m[0] || m[10]>m[1] ||
          m[11]+m[12]+m[13]+m[14]!=m[1]+m[2] || m[21]+m[22]+m[23]+m[24]+m[1]+m[2]!=2*m[0])
           throw std::runtime_error("Frontier bidirectional shift accounting mismatch");
       if(v[0]!=v[12] || v[1]>v[0] || v[2]>v[0] || v[3]>v[0] || v[13]>=16)
           throw std::runtime_error("Frontier path reuse accounting mismatch");
   }
   if(waveCapacity){
       const auto bytes=frontier_wave::waveBytes(waveCapacity);
       if(counters[30]!=waveCapacity || counters[31]!=bytes)
           throw std::runtime_error("Frontier wave layout mismatch");
       if(report)std::fprintf(stderr,"[FrontierWave] frame=%llu slots=%u bytes=%u stride=%u batches=%u\n",
           static_cast<unsigned long long>(f.frame),waveCapacity,bytes,
           frontier_wave::waveSlotStride+frontier_wave::waveIndexBytes,
           (size.width*size.height+waveCapacity-1)/waveCapacity);
       for(unsigned spec=0;spec<2;++spec){
           unsigned expected=0;
           for(unsigned depth=0;depth<4;++depth){
               auto* v=counters+frontier_wave::waveCounterBase+(4*spec+depth)*frontier_wave::waveDepthCounters;
               auto* groups=counters+frontier_wave::waveDispatchBase+(4*spec+depth)*4;
               if(report)std::fprintf(stderr,"[FrontierBounce] frame=%llu spec=%u depth=%u input=%u stop=%u next=%u shadow=%u hit=%u miss=%u generate=%u null=%u transmit=%u reflect=%u reduce=%u pixels=%u intersect=%u lit=%u invalid=%u overflow=%u trace_groups=%u hit_groups=%u miss_groups=%u shadow_groups=%u\n",
                   static_cast<unsigned long long>(f.frame),spec,depth,v[0],v[1],v[2],v[3],v[4],v[5],v[6],
                   v[7],v[8],v[9],v[10],v[11],v[12],v[13],v[14],v[15],groups[0],groups[1],groups[2],groups[3]);
               if(!depth)expected=v[6];
               if(v[14] || v[15] || v[0]!=expected || v[0]!=v[1]+v[2] || v[0]!=v[7]+v[12] ||
                  v[12]!=v[4]+v[5] || v[3]!=v[13] || v[3]>v[4] || v[6]!=v[10] || v[2]>v[4])
                   throw std::runtime_error("Frontier wave path conservation failed");
               expected=v[2];
           }
           if(expected)throw std::runtime_error("Frontier wave unfinished path");
       }
   }
   std::array<uint64_t,4> graph{};
   float graphMs=0;
   if(!f.graphTimings.isNull() && d.getQueryPoolResultsWithAvailability(f.graphTimings,0,graph)
      && graph[1] && graph[3] && graph[2]>graph[0]){
       graphMs=float(double(graph[2]-graph[0])*d.getTimestampPeriodNs()*1e-6);
       if(report)std::fprintf(stderr,"[FrontierGraph] gpu_ms=%.4f target=%.3f frame=%llu\n",
           graphMs,previous.frameBudgetMs,static_cast<unsigned long long>(f.frame));
   }
   std::array<uint64_t,12> ticks{};
   double ms[5]{};
   double lightMs=0,totalMs=0;
   if((controller->enabled() || report || soak) && d.getQueryPoolResultsWithAvailability(f.timings,0,ticks)){
     bool valid=true;
     for(int i=0;i<5;++i){
       if(!ticks[2*i+1] || !ticks[2*i+3] || ticks[2*i+2]<ticks[2*i]){valid=false;break;}
       ms[i]=double(ticks[2*i+2]-ticks[2*i])*d.getTimestampPeriodNs()*1e-6;
     }
     if(valid){
        lightMs=ms[0]+ms[1]+ms[2];
        totalMs=lightMs+ms[3]+ms[4];
        if(report)std::fprintf(stderr,"[FrontierRT] gpu_ms candidates=%.4f visibility_diffuse=%.4f ggx=%.4f denoise=%.4f composite=%.4f frame=%llu\n",
            ms[0],ms[1],ms[2],ms[3],ms[4],static_cast<unsigned long long>(f.frame));
     }
   }
   const bool noFeedback=std::getenv("MGIP_FRONTIER_NO_FEEDBACK")!=nullptr;
   const auto status=retiring && controller->enabled()?FrontierBudget::Status::stale:
       controller->observe({f.budgetVersion,noFeedback?0:graphMs,
                                        noFeedback?0:lightMs,noFeedback?0:totalMs});
   if(soak) {
       // One small record for every retired submission, including the tail.
       // Avoid verbose per-bounce output in long fixed-camera sessions.
       std::fprintf(stderr,"[FrontierSoak] graph=%llu gpu_ms=%.5f lighting_ms=%.5f allocated_bytes=%llu scale=%.5f rays=%u pressure=%u paths=%u guided=%u cache_hits=%u reused=%u mismatches=%u\n",
           static_cast<unsigned long long>(f.graphFrame),graphMs,lightMs,
           static_cast<unsigned long long>(f.allocatedBytes),f.resolution,f.sampleLimit,f.pressure,
           counters[5]+counters[7],counters[25],counters[10],pathCount?counters[214]:0,
           pathCount?counters[222]:0);
   }
   if(report || (controller->enabled() && status!=FrontierBudget::Status::measuring)){
       static_assert((frontier_wave::budgetCounters+22)*4<=frontier_wave::waveMetricsBytes);
       const auto* b=counters+frontier_wave::budgetCounters;
       const auto next=controller->current();
       std::fprintf(stderr,"[FrontierBudget] graph=%llu frame=%llu allocated_bytes=%llu generation=%llu status=%s missing=%u scale=%.5f rays=%u pressure=%u gpu_ms=%.5f lighting_ms=%.5f next_scale=%.5f next_rays=%u next_pressure=%u deferred=%u skipped=%u skipped_temporal=%u replay=%u reconnect=%u adaptive_deferred=%u diffuse=%u,%u,%u,%u,%u,%u,%u,%u specular=%u,%u,%u,%u,%u,%u,%u,%u\n",
         static_cast<unsigned long long>(f.graphFrame),static_cast<unsigned long long>(f.frame),
         static_cast<unsigned long long>(f.allocatedBytes),static_cast<unsigned long long>(f.budgetVersion),FrontierBudget::name(status),controller->missing(),f.resolution,
         f.sampleLimit,f.pressure,graphMs,lightMs,next.scale,next.samples,next.pressure,b[16],b[17],b[18],b[19],b[20],b[21],
         b[0],b[1],b[2],b[3],b[4],b[5],b[6],b[7],b[8],b[9],b[10],b[11],b[12],b[13],b[14],b[15]);
   }
   f.token={};
 }
 Constants constants{};
 unsigned nextStage{};
};

bool FrontierHybridFeature::available() noexcept { return true; }

void FrontierHybridFeature::shutdown(){
    // Shutdown already waits for pending state resources. Keep queries and
    // argument tables alive through the readback of the last two frames.
    for(auto& old:retired){
        if(old->latest.isValid())old->owner->wait(old->latest);
        old->drain();
    }
    if(state){
        if(state->latest.isValid())state->owner->wait(state->latest);
        state->drain(true);
    }
    state.reset();
    retired.clear();
    scalerPool.clear();
}

void FrontierHybridFeature::deactivate(){
    if(state) state->valid=false;
    std::erase_if(retired,[](const auto& old){
        return old->retire();
    });
}

void FrontierHybridFeature::schedule(PassExecutor& graph,IndirectLighting& lighting){
    auto& targets=lighting.m_sceneTargets;
    const auto extent=targets.getSceneExtent();
    const auto output=targets.hdrExtent();
    if(targets.getSceneColorHdrFormat()!=TextureFormat::rgba16Sfloat)
        throw std::runtime_error("Frontier HybridRT requires RGBA16F HDR");
    std::erase_if(retired,[](const auto& old){
        return old->retire();
    });
    const uint32_t waveCapacity=settings.wavefront ?
        frontier_wave::slots(uint64_t(extent.width)*extent.height,settings.queueCapacity) : 0;
    if(settings.wavefront && !waveCapacity) throw std::invalid_argument("Invalid wavefront extent or capacity");
    const unsigned cacheSlots=settings.worldCache ? settings.cacheSlots:0;
    if(!state || state->temporalStorage!=settings.upscale || state->pathCount!=settings.pathReuse || state->guideStorage!=settings.guiding ||
       state->cacheSlots!=cacheSlots || state->denoise!=settings.denoise || state->waveCapacity!=waveCapacity || state->reuseLobes!=settings.pathReuse || state->output.width!=output.width || state->output.height!=output.height || state->cacheStorage!=settings.worldCache || state->momentStorage!=settings.adaptive || state->size.width!=extent.width || state->size.height!=extent.height){
        auto programs=state?state->programs:nullptr;
        // Retire native scalers outside command recording. Releasing an old
        // MetalFX scaler while encoding its successor can invalidate GPU work.
        if(state && state->retire()){
            if(scalerPool.size()>=9){
                state->d.waitIdle();
                scalerPool.erase(scalerPool.begin());
            }
            if(state->native) scalerPool.push_back({state->size,state->output,std::move(state->native)});
            state.reset();
        }
        auto next=std::make_shared<State>(lighting.m_submission.getRHIDevice(),extent);
        next->programs=std::move(programs);
        next->output=output;
        next->controller=&budget;
        next->pathCount=settings.pathReuse;next->guideStorage=settings.guiding;
        next->reuseLobes=settings.pathReuse;
        next->denoise=settings.denoise;
        for(auto it=scalerPool.begin();settings.denoise && it!=scalerPool.end();++it){
            if(it->input.width==extent.width && it->input.height==extent.height &&
               it->output.width==output.width && it->output.height==output.height){
                next->native=std::move(it->value);
                scalerPool.erase(it);
                break;
            }
        }
        next->waveCapacity=waveCapacity;next->cacheSlots=cacheSlots;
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
    denoiser=!state->denoise?"none":state->native?"MTL4FXTemporalDenoisedScaler":filterName;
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
        if(!settings.denoise && step==Stage::denoise)continue;
        node.name=labels[i];
        node.declare(step,images,buffers,bool(state->native),settings.denoise);
        node.record=[this,&lighting,step](const PassContext& context){
            if(step==Stage::candidates)prepare(lighting,context);
            auto& view=*state;
            if(!view.denoise && view.nextStage==unsigned(Stage::denoise))++view.nextStage;
            if(unsigned(step)!=view.nextStage++)throw std::logic_error("Missing Frontier signal producer");
            hybrid::recordStage(step,context,lighting.m_sceneTargets.getSceneColorHdrImage(),settings.compact,
                {view.native.get(),view.guides,view.slots.at(context.frameIndex),view.constants,view.kernels,view.size,view.output,view.initialized,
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
    auto& scene=m_rays->scene;
    auto& db=scene.geometryMaterialDB;
    state.kernels=state.programs->select({db.simpleOpaqueScene(),cfg.wavefront,cfg.pathReuse!=0,
                                         db.residentOpaqueWithoutEmitters()});
    const auto textures=db.getBindlessTextureViews();
    if(textures.size()>db.kMaxBindlessMaterialTextures)
        throw std::runtime_error("Frontier material texture capacity exceeded");
    const auto& params=*context.params;
    const auto& camera=*params.cameraUniforms;
    const auto& sun=params.lightSettings;
    const auto& options=params.debugOptions;
    glm::mat4 projection=camera.projection;
    if(options.frontierUpscale || options.frontierNativeAA){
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
    pc.position=glm::vec4(glm::vec3(camera.cameraPosition),-float(state.waveCapacity));
    // Hybrid has no primary ray generator. Reuse its free camera fields
    // for the previous clip W row and previous clip XYW of today's eye.
    const auto& prevVP=camera.prevUnjitteredViewProjection;
    const glm::vec4 prevEye=prevVP*glm::vec4(glm::vec3(camera.cameraPosition),1);
    pc.forward=glm::vec4(forward,prevEye.w);
    pc.right=glm::transpose(prevVP)[3];
    pc.sun=glm::vec4(glm::dot(sun.direction,sun.direction)>0?glm::normalize(-sun.direction):glm::vec3(0,1,0),float(cfg.seed));
    const unsigned reuseFlags=(cfg.reuseTemporal?1u:0u)|(cfg.reuseSpatial?2u:0u)|(cfg.reuseValidate?4u:0u)|(cfg.shiftMapping<<3);
    pc.color=glm::vec4(sun.color,float(textures.size()+(m_data.m_virtualTextures?32768u:0u)+(db.hasTransmission()?65536u:0u)+(reuseFlags<<17)));
    pc.params0={0,float(state.frame&0xffffff),float((cfg.restir?1:0)|(cfg.compact?2:0)|(cfg.lightTree?1024:0)|(cfg.pathReuse<<11)|(cfg.guiding?32768:0)|(cfg.wavefront?65536:0)|(cfg.denoise?0:131072)|
        (cfg.objectMotion?64:0)|((cfg.wavefront || (cfg.adaptive && cfg.compact && cfg.samples>1))?32:0)|(cfg.worldCache?4:0)|(cfg.adaptive?8:0)|(scene.lastUpdate.revision!=state.geometryRevision?16:0)),float(options.frontierAov ? 64u+options.frontierAov : cfg.view)};
    pc.params1={cfg.maxDistance,cfg.bias,options.referenceSkyYaw,options.enableIBL?options.iblIntensity:0.f};
    pc.extent={float(extent.width),float(extent.height),prevEye.x,prevEye.y};
    pc.params2={float(points),float(spots),float(cfg.samples),float(cfg.bounces)};
    pc.inverse=camera.inverseViewProjection;
    uint64_t key=scene.topology;
    auto mix=[&](uint64_t x){key=(key^x)*1099511628211ull;};
    // Rigid refits retain motion history. Known single revisions permit local cache invalidation.
    const bool compactSurface=options.frontierCompact && compactSurfaceSlot && compactSurfaceSlot->isValid();
    mix(compactSurface);
    mix(m_peerLighting.getLightContentKey());
    const float sunRadius=options.sunRadius(lighting.getDDGIConfig().rtSunAngularRadius);
    mix(std::bit_cast<uint32_t>(sunRadius));
    mix(options.frontierCyclesLights);
    for(unsigned j=0;j<4;++j){
        mix(std::bit_cast<uint32_t>(pc.sun[j]));
        mix(std::bit_cast<uint32_t>(pc.color[j]));
        mix(std::bit_cast<uint32_t>(pc.params1[j]));
    }
    const uint64_t worldKey=key;
    // A page substitution changes local geometry. Velocity tiles already
    // reject those pixels, including when object motion is disabled.
    const bool streaming=!scene.pageDraws.empty();
    mix((cfg.objectMotion || streaming)?scene.materialRevision:scene.lastUpdate.revision);
    if(streaming && !cfg.objectMotion)mix(scene.poseRevision);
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
    // Camera cuts discard screen-space history. The two world generations
    // survive a camera change with otherwise identical lighting/geometry.
    const bool reset=reason!=nullptr;
    const bool shareWorld=state.valid && worldKey==state.worldRevision && integrator==state.previous;
    if(cfg.guiding && shareWorld && key==state.revision && scene.lastUpdate.revision==state.geometryRevision)
        pc.params0.z+=8388608.f;
    if(cfg.worldCache){
        pc.params0.z+=float(unsigned(std::countr_zero(cfg.cacheSlots/frontier_cache::cellMinSlots))<<18);
        if(shareWorld)pc.params0.z+=4194304.f;
    }
    // RNG and denoiser phase belong to the active integration history.
    // Keep the submission counter and resource retirement timeline monotonic.
    const uint32_t sampleFrame=reset ? 0u : state.sampleFrame;
    // params0.y indexes persistent GPU generations. Camera cuts restart
    // sampling but must not rewind the cache or reservoir ping-pong slots.
    // params3.x retains the zero history sentinel, including at 24-bit wrap.
    const float historyPhase=reset ? 0.f : float(1u+((sampleFrame-1u)&0xffffffu));

    if(reset)budget.discontinuity();
    // These changes reallocate work but leave history, material and light
    // identity intact. Keep feedback parameters out of invalidation keys.
    // A subpixel sample can cross silhouettes even with identical poses.
    // Accumulate coverage only across an unchanged scene and camera.
    f.staticCoverage=!reset && key==state.revision && state.previousView==camera.view &&
        scene.lastUpdate.revision==state.geometryRevision;
    f.budgetVersion=budget.version();
    f.graphFrame=context.frameNumber;
    f.allocatedBytes=(std::getenv("MGIP_FRONTIER_STATS") || std::getenv("MGIP_FRONTIER_SOAK"))
        ? state.d.currentAllocatedBytes() : 0;
    f.resolution=resolutionScale;
    f.pressure=budget.current().pressure;
    f.sampleLimit=budget.current().samples;
    pc.color.w+=float(f.pressure<<22);
    state.rayScale=budget.rayScale();
    if(options.frontierUpscale && !state.native)pc.params0.z+=512.f;
    const glm::vec2 jitter(options.frontierJitterX,options.frontierJitterY);
    state.guides.jitterX=jitter.x;
    state.guides.jitterY=jitter.y;
    if(std::getenv("MGIP_FRONTIER_STATS"))
        std::fprintf(stderr,"[FrontierRT] render=%ux%u output=%ux%u jitter=%.5f,%.5f resolution=%.4f tree=%u reuse=%u\n",
            extent.width,extent.height,state.output.width,state.output.height,jitter.x,jitter.y,resolutionScale,unsigned(cfg.lightTree),cfg.pathReuse);
    // The Cycles preset has a fixed positive radius. Encode its indirect
    // sampling policy in the sign, keeping the two pressure bits intact.
    pc.params3={historyPhase,float(db.getEmissiveLightCount()),
                options.frontierCyclesLights ? -sunRadius : sunRadius,state.rayScale};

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
    if(streaming && instances.size()!=scene.pageDraws.size())
        throw std::runtime_error("Stale ray page motion map");
    const size_t poseCount=streaming?size_t(*std::max_element(scene.pageDraws.begin(),scene.pageDraws.end()))+1
                                    :instances.size();
    const bool dynamic=cfg.objectMotion && changed && !reset && state.submittedInstances.size()==poseCount;
    const bool local=cfg.worldCache && changed && shareWorld && !scene.lastUpdate.emitterChanged &&
        scene.lastUpdate.hasDirtyBounds && state.geometryRevision+1==scene.lastUpdate.revision;
    const size_t matrices=dynamic || local?instances.size()+2:1;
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
    if(dynamic || local){
        auto* bytes=static_cast<std::byte*>(device.mapBuffer(f.previousInstances));
        if(!bytes)throw std::runtime_error("Cannot map reflection motion history");
        std::memcpy(bytes,glm::value_ptr(prevVP),sizeof(glm::mat4));
        if(local){
            const glm::vec4 bounds[]{glm::vec4(scene.lastUpdate.dirtyMin-2.f,0),
                                     glm::vec4(scene.lastUpdate.dirtyMax+2.f,0)};
            std::memcpy(bytes+sizeof(glm::mat4),bounds,sizeof(bounds));
            pc.params0.z+=16384.f;
        }
        if(dynamic && streaming) {
            for(size_t i=0;i<instances.size();++i)
                std::memcpy(bytes+(i+2)*sizeof(glm::mat4),&state.submittedInstances[scene.pageDraws[i]],sizeof(glm::mat4));
        } else if(dynamic) {
            std::memcpy(bytes+2*sizeof(glm::mat4),state.submittedInstances.data(),instances.size()*sizeof(glm::mat4));
        }
        device.unmapBuffer(f.previousInstances);
        if(dynamic)pc.params0.z+=128.f;
        if(scene.lastUpdate.blasBuilds || scene.lastUpdate.blasRefits)pc.params0.z+=256.f;
    }
    if(cfg.worldCache && shareWorld && changed && !(unsigned(pc.params0.z)&16384u))
        pc.params0.z-=4194304.f;
    if(cfg.worldCache && std::getenv("MGIP_FRONTIER_STATS"))
        std::fprintf(stderr,"[FrontierCacheUpdate] frame=%u mode=%s changed=%u emitter=%u\n",state.frame,
            !(unsigned(pc.params0.z)&4194304u)?"reset":local?"local":"keep",
            unsigned(changed),unsigned(changed && scene.lastUpdate.emitterChanged));
    std::vector<glm::mat4> newInstances;
    if(cfg.objectMotion && (changed || reset)){
        newInstances.resize(poseCount);
        for(size_t i=0;i<instances.size();++i)
            newInstances[streaming?scene.pageDraws[i]:i]=glm::make_mat4(instances[i].transform);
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
    const ArgumentWrite feedback{.binding=numUavs-1,.type=A::storageBuffer,
        .buffer=m_data.m_textureFeedback,.accessIntent=ArgumentAccessIntent::readWrite};
    for(auto table:{f.uav,f.compact})device.updateArgumentTable(table,std::span{&feedback,1});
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
    else if(cfg.denoise){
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
    lighting.m_policy.onSubmission=[&state,&f,key,sampleFrame,worldKey,poses=std::move(newInstances),geometry=scene.lastUpdate.revision,time=params.timeSeconds,serial=pass.cameraCut,integrator,view=camera.view,projection,jitter]
        (Queue& q,SubmissionToken token) mutable {
#ifdef MGIP_FRONTIER_NRD
        if(integrator.denoise && !state.native)state.filter.finish(q,token);
#endif
        state.valid=token.isValid();
        if(!state.valid)return;
        if(!poses.empty())state.submittedInstances=std::move(poses);
        state.initialized=true;
        state.latest=f.token=token;state.owner=&q;
        state.worldRevision=worldKey;
        state.previousTime=time;state.revision=key;state.geometryRevision=geometry;state.serial=serial;state.previous=integrator;
        state.previousJitter=jitter;state.previousView=view;state.previousProjection=projection;
        state.sampleFrame=sampleFrame+1;
        f.frame=state.frame++;
    };
    if(reset || state.frame<8 || std::getenv("MGIP_FRONTIER_STATS"))std::fprintf(stderr,"[FrontierRT] frame=%u extent=%ux%u reset=%d reason=%s lights=%u/%u/%u restir=%d compact=%d motion=%d cache=%d adaptive=%d scale=%.3f denoiser=%s dispatches=%u\n",
        state.frame,extent.width,extent.height,int(reset),reason?reason:"continue",points,spots,db.getEmissiveLightCount(),int(cfg.restir),int(cfg.compact),int(cfg.objectMotion),int(cfg.worldCache),int(cfg.adaptive),state.rayScale,denoiser,
#ifdef MGIP_FRONTIER_NRD
        !cfg.denoise?0u:state.native?1u:state.filter.dispatchCount());
#else
        cfg.denoise?1u:0u);
#endif
    scene.asManager.bindResidency(*context.commandBuffer);
    state.constants=pc;
    state.nextStage=0;
}
}

#endif
