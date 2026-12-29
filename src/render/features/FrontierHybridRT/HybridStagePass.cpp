#include "../../diagnostics/FrontierTimeline.h"
#include "HybridStageBindings.h"
#include "../../../../shaders/frontier_wave_layout.h"
#include "../../../../shaders/frontier_cache_layout.h"
#include "../../../../shaders/frontier_guide_layout.h"
#include "../../resources/ArgumentTables.h"
#include <algorithm>
#include <cstdlib>
#include <stdexcept>

namespace demo {
using S = rhi::ResourceState;

rhi::PipelineHandle hybrid::HybridKernels::select(unsigned stage) const {
    using namespace frontier_wave;
    if(singleEntry)return handles[common];
    // Non-queue stages are unencoded. Queue work packs its depth,
    // sample, lobe and capacity above the low five phase bits.
    unsigned program=common;
    if(stage>=27 && stage<=29)program=temporal+stage-27;
    else if(stage>=waveGenerate && stage!=30 && stage!=31){
        const unsigned phase=stage&31;
        program=phase==waveIntersect || phase==waveShadow ? rays : wave;
    }
    if(handles[program].isNull())throw std::logic_error("Frontier dispatched an inactive Metal program");
    return handles[program];
}

void HybridStagePass::declare(Stage step, const std::array<TextureHandle,12>& images,
                              const std::array<BufferHandle,5>& buffers, bool native,bool denoise) {
    using D=PassResourceDependency;
    using R=demo::ResourceAccess;
    constexpr auto compute=rhi::StageFlags::compute;
    constexpr auto writes=rhi::HazardFlags::textureWrites;
    inputs.clear();
    auto image=[&](unsigned id,R access){
        auto dep=D::texture(images[id],access,compute,writes,S::ShaderWrite);
        inputs.push_back(access==R::write?dep.required():dep.connected());
    };
    auto buffer=[&](unsigned id,R access){
        auto dep=D::buffer(buffers[id],access,compute,rhi::HazardFlags::bufferWrites);
        inputs.push_back(access==R::write?dep.required():dep.connected());
    };
    if(step!=Stage::denoise || native){
        for(auto handle:{kPassSceneDepthHandle,kPassGBuffer0Handle,kPassGBuffer1Handle,kPassGBuffer2Handle})
            inputs.push_back(D::texture(handle,R::read,compute,writes,S::ShaderRead).required());
    }
    if(step==Stage::direct || step==Stage::candidates || step==Stage::composite || (native && step==Stage::denoise))
        inputs.push_back(D::texture(kPassVelocityHandle,R::read,compute,writes,S::ShaderRead).required());
    if(step!=Stage::denoise)
        buffer(4,step==Stage::candidates?R::write:R::readWrite);
    switch(step){
    case Stage::candidates:
        // Imported previous-frame distance, before this frame's producer.
        inputs.push_back(D::texture(images[11],R::read,compute,writes,S::ShaderWrite).required(false));
        buffer(1,R::write);buffer(2,R::write);buffer(3,R::write);
        break;
    case Stage::direct:
        buffer(1,R::read);buffer(2,R::read);
        for(unsigned id:{3u,4u,5u,8u,9u}) image(id,R::write);
        break;
    case Stage::diffuse:
        buffer(1,R::readWrite);buffer(2,R::readWrite);buffer(3,R::readWrite);
        image(5,R::read);image(8,R::read);image(1,R::write);image(10,R::write);
        break;
    case Stage::tiles:
        buffer(1,R::readWrite);image(5,R::read);
        buffer(2,R::readWrite);buffer(3,R::readWrite);
        image(2,R::write);image(11,R::write);
        break;
    case Stage::reflection:
        buffer(1,R::readWrite);buffer(2,R::readWrite);buffer(3,R::readWrite);
        image(5,R::readWrite);
        for(unsigned id:{2u,9u,11u}) image(id,R::readWrite);
        break;
    case Stage::denoise:
        if(!native)image(11,R::read);
        if(native) for(unsigned id=8;id<12;++id)image(id,R::read);
        for(unsigned id=1;id<=5;++id)image(id,native && id<5?R::readWrite:R::read);
        image(6,R::write);image(7,R::write);
        break;
    case Stage::composite:
        for(unsigned id=5;id<12;++id){
            if(!denoise && (id==6 || id==7))continue;
            image(id,id==8 && !native && denoise?R::readWrite:R::read);
        }
        inputs.push_back(D::texture(kPassSceneColorHdrHandle,R::write,rhi::StageFlags::transfer,
            writes,S::TransferDst).required());
        break;
    default:throw std::logic_error("Invalid Frontier stage");
    }
}

namespace hybrid {
void recordStage(HybridStagePass::Stage step, const PassContext& context,
                 TextureHandle sceneHdr, bool compact, StageBindings bindings) {
   using namespace rhi;
   using Stage = HybridStagePass::Stage;
#ifndef MGIP_FRONTIER_NRD
   auto& [native,guides,f,constants,kernels,size,output,initialized,images,buffers,filterHistory]=bindings;
#else
   auto& [native,guides,f,constants,kernels,size,output,initialized,images,buffers,filter,inputs]=bindings;
#endif
   auto& cmd=*context.commandBuffer;
   auto pc=constants;
   if(pc.params0.w==37){
     if(!native || size.width!=output.width || size.height!=output.height)
         throw std::logic_error("RawMean requires full-resolution MetalFX denoising");
     pc.params0.w=0;
   }
   const unsigned cellGroups=(frontier_cache::cellMinSlots<<((unsigned(pc.params0.z)>>18)&15u))/64u;
   const bool wave=(unsigned(pc.params0.z)&65536u)!=0;
   const bool queued=(unsigned(pc.params0.z)&32u)!=0;
   if(queued)compact=false; // Queue dispatches span exactly width * height pixels.
   auto buffer=[&](int index,S before,S after){
     const BufferBarrier barrier{buffers[index],before,after};cmd.resourceBarrier({},std::span{&barrier,1});
   };
   auto image=[&](int index,S before,S after){
     const TextureBarrier barrier{images[index].image,before,after};cmd.resourceBarrier(std::span{&barrier,1},{});
   };
   const uint32_t w=(size.width+7)/8,h=(size.height+7)/8;
   // Bound compute work per encoder while preserving global pixel IDs.
   // The compact reflection list remains GPU-generated and is consumed
   // directly in tile-index ranges, without CPU synchronization.
   const unsigned bandRows=std::max(1u,1024u/w);
   const bool banded=native && !queued && !wave && h>bandRows &&
       std::getenv("MGIP_FRONTIER_BANDS");
   auto dispatch=[&](unsigned stage,bool indirect=false,unsigned groups=0,unsigned argumentOffset=0,
                     unsigned row=0,unsigned rows=0){
      pc.params0.x=rows ? -float(row*8+stage) : float(stage);
      auto* enc=cmd.beginComputePass();
      enc->setPipeline(kernels.select(stage));
      enc->setArgumentTable(0,f.srv);
      enc->setArgumentTable(1,indirect?f.compact:f.uav);
      enc->setArgumentTable(2,f.sampler);
      enc->setRootConstants(kPrimaryRootConstantsSlot,std::as_bytes(std::span{&pc,1}));
      if(indirect)enc->dispatchIndirect({buffers[3],argumentOffset});
      else if(groups)enc->dispatch({groups,1,1});
      else if(!stage)enc->dispatch({1,1,1});
      else if(stage==11)enc->dispatch({1,1,1});
      else if(stage==10)enc->dispatch({(output.width+7)/8,(output.height+7)/8,1});
      else enc->dispatch({w,rows ? rows : h,1});
      cmd.endEncoding();
   };
   auto tracePixels=[&](unsigned stage,bool indirect){
      if(!banded){
          dispatch(stage,indirect);
          return;
      }
      for(unsigned row=0;row<h;row+=bandRows)
          dispatch(stage,false,0,0,row,std::min(bandRows,h-row));
   };
   auto traceWave=[&](bool spec){
      using namespace frontier_wave;
      const unsigned capacity=unsigned(-constants.position.w);
      const unsigned pixels=size.width*size.height;
      const unsigned samples=std::min(f.sampleLimit,unsigned(constants.params2.z));
      const unsigned bounces=unsigned(constants.params2.w);
      // Each batch has independent lanes. Consume samples in order, retaining
      // per-pixel sums and RNGs, without reading the GPU work count on CPU.
      for(unsigned base=0;base<pixels;base+=capacity){
         pc.position.w=-float(base);
         const unsigned groups=(std::min(capacity,pixels-base)+waveGroupSize-1)/waveGroupSize;
         for(unsigned j=0;j<samples;++j){
            auto issue=[&](unsigned phase,unsigned depth,unsigned count=0,unsigned offset=0){
               dispatch(opcode(phase,depth,j,spec,capacity),count==0,count,offset);
               buffer(2,S::ShaderWrite,S::ShaderWrite);
               buffer(4,S::ShaderWrite,S::ShaderWrite);
            };
            issue(waveClear,0,1);
            issue(waveGenerate,0,groups);
            for(unsigned depth=0;depth<bounces;++depth){
               static const char* names[]={"bounce.1","bounce.2","bounce.3","bounce.4"};
               frontier_trace::Span bounce(names[depth],&cmd);
               issue(wavePrepare,depth,1);
               // The indirect command is only bound for read during these
               // dispatches. f.compact binds a separate scratch UAV at u15.
               buffer(3,S::ShaderWrite,S::IndirectArgument);
               issue(waveIntersect,depth,0,waveTraceArgs);
               buffer(3,S::IndirectArgument,S::ShaderWrite);
               issue(wavePrepareHits,depth,1);
               buffer(3,S::ShaderWrite,S::IndirectArgument);
               issue(waveMiss,depth,0,waveMissArgs);
               issue(waveShade,depth,0,waveHitArgs);
               buffer(3,S::IndirectArgument,S::ShaderWrite);
               issue(wavePrepareShadows,depth,1);
               buffer(3,S::ShaderWrite,S::IndirectArgument);
               issue(waveShadow,depth,0,waveShadowArgs);
               issue(waveAdvance,depth,0,waveHitArgs);
               buffer(3,S::IndirectArgument,S::ShaderWrite);
            }
            if(!j && !spec && (unsigned(pc.params0.z)&32768u))buffer(1,S::ShaderWrite,S::ShaderWrite);
            issue(waveReduce,0,groups);
            if(unsigned(pc.params0.z)&(4u|32768u))buffer(1,S::ShaderWrite,S::ShaderWrite);
            buffer(0,S::ShaderWrite,S::ShaderWrite);
         }
      }
   };
   auto reusePaths=[&](bool spec){
      if(((unsigned(pc.params0.z)>>11)&3u)<=unsigned(spec))return;
      pc.position.w=spec?-1.f:0.f;
      // Initial samples, immutable temporal generation, current-frame
      // neighbors and final replay are separated by GPU storage barriers.
      for(unsigned phase=27;phase<=29;++phase){
         static const char* names[]={"reuse.temporal","reuse.spatial","reuse.validate"};
         frontier_trace::Span phaseTime(names[phase-27],&cmd);
         buffer(0,S::ShaderWrite,S::ShaderWrite);
         buffer(4,S::ShaderWrite,S::ShaderWrite);
         dispatch(phase);
      }
      buffer(0,S::ShaderWrite,S::ShaderWrite);
   };
   // Persistent history and counters cross frames. PassExecutor handles
   // same-frame signal hazards; NRD transitions its private pool internally.
   switch(step){
   case Stage::candidates:
     for(unsigned i=0;i<images.size();++i)image(i,initialized?S::ShaderWrite:S::Undefined,S::ShaderWrite);
     for(unsigned i=0;i<buffers.size();++i)buffer(i,initialized?S::ShaderWrite:S::Undefined,S::ShaderWrite);
     frontier_trace::hybrid(uint64_t(pc.params0.y));
     cmd.resetQueryPool(f.timings,0,6);
     cmd.writeTimestamp(f.timings,0,false);
     dispatch(0);
     if(queued)buffer(2,S::ShaderWrite,S::ShaderWrite);
     // Cache retirement increments metrics. A group barrier cannot
     // order it after the frame-wide reset in another workgroup.
     if(unsigned(pc.params0.z)&4u){
         buffer(4,S::ShaderWrite,S::ShaderWrite);
         frontier_trace::Span profile("cache.prepare",&cmd);
         dispatch(14,false,cellGroups);
         buffer(0,S::ShaderWrite,S::ShaderWrite);
     }
     if(unsigned(pc.params0.z)&32768u){
         frontier_trace::Span profile("guide.prepare",&cmd);
         dispatch(30,false,frontier_guide::guideTrials/64);
         buffer(0,S::ShaderWrite,S::ShaderWrite);
         buffer(1,S::ShaderWrite,S::ShaderWrite);
     }
     buffer(3,S::ShaderWrite,S::ShaderWrite);
     buffer(4,S::ShaderWrite,S::ShaderWrite);
     if(unsigned(pc.params0.z)&1024u){
        frontier_trace::Span tree("di.light_tree",&cmd);
        dispatch(11);
        buffer(1,S::ShaderWrite,S::ShaderWrite);
     }
     dispatch(1);
     buffer(0,S::ShaderWrite,S::ShaderWrite);
     cmd.writeTimestamp(f.timings,1,true);
     break;
   case Stage::direct:
     dispatch(2);
     break;
   case Stage::diffuse:
     if(unsigned(pc.params0.z)&(12u|6144u|32768u))buffer(0,S::ShaderWrite,S::ShaderWrite);
     if(wave){
       traceWave(false);
       reusePaths(false);
       cmd.writeTimestamp(f.timings,2,true);
       break;
     }
     if(queued){
       dispatch(9);
       buffer(2,S::ShaderWrite,S::ShaderWrite);
     }
     tracePixels(5,false);
     if(queued){
         // Transmission has a separate indirect workload. Its invocations
         // address disjoint pixels but share counters and the world cache.
         buffer(3,S::ShaderWrite,S::IndirectArgument);
         buffer(0,S::ShaderWrite,S::ShaderWrite);
         buffer(4,S::ShaderWrite,S::ShaderWrite);
         if(unsigned(pc.params0.z)&(4u|32768u))buffer(1,S::ShaderWrite,S::ShaderWrite);
         dispatch(12,true);
         buffer(3,S::IndirectArgument,S::ShaderWrite);
     }
     reusePaths(false);
     cmd.writeTimestamp(f.timings,2,true);
     break;
   case Stage::tiles:
     // The full-screen reflection kernel writes misses too. It needs
     // neither an indirect list nor an extra clear when compaction is off.
     if(wave || (!queued && !compact))break;
     if(queued)buffer(2,S::ShaderWrite,S::ShaderWrite);
     dispatch(6);
     if(queued)buffer(2,S::ShaderWrite,S::ShaderWrite);
     break;
   case Stage::reflection:
     if(compact)buffer(3,S::ShaderWrite,banded?S::ShaderWrite:S::IndirectArgument);
     if(unsigned(pc.params0.z)&(12u|6144u|32768u))buffer(0,S::ShaderWrite,S::ShaderWrite);
     if(wave)traceWave(true);
     else tracePixels(3,compact);
     if(compact && !banded)buffer(3,S::IndirectArgument,S::ShaderWrite);
     reusePaths(true);
     if(unsigned(pc.params0.z)&4u){
        buffer(0,S::ShaderWrite,S::ShaderWrite);
        buffer(1,S::ShaderWrite,S::ShaderWrite);
        frontier_trace::Span profile("cache.publish",&cmd);
         dispatch(13,false,cellGroups);
        buffer(0,S::ShaderWrite,S::ShaderWrite);
     }
     if(unsigned(pc.params0.z)&32768u){
        buffer(0,S::ShaderWrite,S::ShaderWrite);
        buffer(1,S::ShaderWrite,S::ShaderWrite);
        frontier_trace::Span profile("guide.publish",&cmd);
         dispatch(31,false,frontier_guide::guideSlots/64);
        buffer(0,S::ShaderWrite,S::ShaderWrite);
     }
     cmd.writeTimestamp(f.timings,3,true);
     if(unsigned(pc.params0.z)&131072u)cmd.writeTimestamp(f.timings,4,true);
     break;
   case Stage::denoise:
     if(native){
       const TextureBarrier distance{guides.specularDistance,initialized?S::ShaderWrite:S::Undefined,S::ShaderWrite};
       cmd.resourceBarrier(std::span{&distance,1},{});
       // At 1:1, deterministic primary emission can be composited exactly
       // from the same G-buffer sample after filtering the incident light.
       if(pc.params0.w==0 && size.width==output.width && size.height==output.height)
           pc.params0.w=f.staticCoverage?-2.f:-1.f;
       if(pc.params0.w<0)buffer(0,S::ShaderWrite,S::ShaderWrite);
       dispatch(8);
       frontier_trace::Span filterTime("denoise.reconstruct.metalfx",&cmd);
       native->encode(cmd,guides);
     }else{
#ifndef MGIP_FRONTIER_NRD
       const BufferBarrier history{filterHistory,initialized?S::ShaderWrite:S::Undefined,S::ShaderWrite};
       cmd.resourceBarrier({},std::span{&history,1});
       frontier_trace::Span filterTime("denoise.temporal",&cmd);
       dispatch(7);
#else
       frontier_trace::Span filterTime("denoise.reblur",&cmd);
       filter.record(cmd);
       for(unsigned i=1;i<=7;++i)image(i,filter.preparedState(inputs.at(signals[i-1])),S::ShaderWrite);
#endif
     }
     cmd.writeTimestamp(f.timings,4,true);
     break;
   case Stage::composite: {
     buffer(0,S::ShaderWrite,S::ShaderWrite);
     const unsigned view=unsigned(constants.params0.w);
     unsigned source=native && (view==0 || view==12 || view==13)?6:0;
     // Full-size MetalFX input and output share the same pixel grid.
     // Keep debug lobes and scaled reconstructions on their original paths.
     if(native && (view==0 || view==37) && size.width==output.width && size.height==output.height){
         pc.params0.w=f.staticCoverage?-2.f:-1.f;
         // Only change the readout. Keep the denoiser, sample positions,
         // history validity and inputs identical to native Beauty.
         if(view==37)pc.params0.w-=2.f;
         source=0;
     }
     if(!source)dispatch(4);
     if(unsigned(constants.params0.z)&512u){
         // The direct lobe has been consumed by composite. Reuse its image.
         image(0,S::ShaderWrite,S::ShaderWrite);
         image(8,S::ShaderWrite,S::ShaderWrite);
         pc.params2={float(output.width),float(output.height),guides.jitterX,guides.jitterY};
         frontier_trace::Span resolve("reconstruct.temporal",&cmd);
         dispatch(10);
         source=8;
     }
     cmd.writeTimestamp(f.timings,5,true);
     image(source,S::ShaderWrite,S::TransferSrc);
     buffer(4,S::ShaderWrite,S::TransferSrc);
     auto* copy=cmd.beginComputePass();
     TextureBlitDesc blit{};
     blit.srcTexture=images[source].image;blit.dstTexture=sceneHdr;blit.aspect=TextureAspect::color;
     const auto src=source ? output:size;
     blit.srcOffsets[1]={int32_t(src.width),int32_t(src.height),1};
     blit.dstOffsets[1]={int32_t(output.width),int32_t(output.height),1};
     copy->blitTexture(blit);copy->copyBuffer(buffers[4],0,f.readback,0,frontier_wave::waveMetricsBytes);cmd.endEncoding();
     buffer(4,S::TransferSrc,S::ShaderWrite);
     image(source,S::TransferSrc,S::ShaderWrite);
     break;
   }
   default: throw std::logic_error("Invalid Frontier stage");
   }
}
}
}
