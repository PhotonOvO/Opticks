#include "HybridStageBindings.h"
#include "../../resources/ArgumentTables.h"
#include <stdexcept>

namespace demo {
using S = rhi::ResourceState;

void HybridStagePass::declare(Stage step, const std::array<TextureHandle,12>& images,
                              const std::array<BufferHandle,5>& buffers, bool native) {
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
        buffer(1,R::read);buffer(2,R::read);buffer(3,R::read);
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
        for(unsigned id=5;id<12;++id)image(id,id==8 && !native?R::readWrite:R::read);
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
   auto& [native,guides,f,constants,pipeline,size,output,initialized,images,buffers,filterHistory]=bindings;
#else
   auto& [native,guides,f,constants,pipeline,size,output,initialized,images,buffers,filter,inputs]=bindings;
#endif
   auto& cmd=*context.commandBuffer;
   auto pc=constants;
   const bool queued=(unsigned(pc.params0.z)&32u)!=0;
   if(queued)compact=false; // Queue dispatches span exactly width * height pixels.
   auto buffer=[&](int index,S before,S after){
     const BufferBarrier barrier{buffers[index],before,after};cmd.resourceBarrier({},std::span{&barrier,1});
   };
   auto image=[&](int index,S before,S after){
     const TextureBarrier barrier{images[index].image,before,after};cmd.resourceBarrier(std::span{&barrier,1},{});
   };
   const uint32_t w=(size.width+7)/8,h=(size.height+7)/8;
   auto dispatch=[&](unsigned stage,bool indirect=false){
      pc.params0.x=float(stage);
      auto* enc=cmd.beginComputePass();
      enc->setPipeline(pipeline);
      enc->setArgumentTable(0,f.srv);
      enc->setArgumentTable(1,indirect?f.compact:f.uav);
      enc->setArgumentTable(2,f.sampler);
      enc->setRootConstants(kPrimaryRootConstantsSlot,std::as_bytes(std::span{&pc,1}));
      if(indirect)enc->dispatchIndirect({buffers[3],0});
      else if(!stage)enc->dispatch({(unsigned(pc.params0.z)&4u)?4096u:1u,1,1});
      else if(stage==11)enc->dispatch({1,1,1});
      else if(stage==10)enc->dispatch({(output.width+7)/8,(output.height+7)/8,1});
      else enc->dispatch({w,h,1});
      cmd.endEncoding();
   };
   // Persistent history and counters cross frames. PassExecutor handles
   // same-frame signal hazards; NRD transitions its private pool internally.
   switch(step){
   case Stage::candidates:
     for(unsigned i=0;i<images.size();++i)image(i,initialized?S::ShaderWrite:S::Undefined,S::ShaderWrite);
     for(unsigned i=0;i<buffers.size();++i)buffer(i,initialized?S::ShaderWrite:S::Undefined,S::ShaderWrite);
     cmd.resetQueryPool(f.timings,0,6);
     cmd.writeTimestamp(f.timings,0,false);
     dispatch(0);
     if(queued)buffer(2,S::ShaderWrite,S::ShaderWrite);
     if(unsigned(pc.params0.z)&4u)buffer(0,S::ShaderWrite,S::ShaderWrite);
     buffer(3,S::ShaderWrite,S::ShaderWrite);
     buffer(4,S::ShaderWrite,S::ShaderWrite);
     if(unsigned(pc.params0.z)&1024u){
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
     if(queued){
       if(unsigned(pc.params0.z)&65536u)buffer(1,S::ShaderWrite,S::ShaderWrite);
       dispatch(9);
       if(unsigned(pc.params0.z)&65536u)buffer(1,S::ShaderWrite,S::ShaderWrite);
       buffer(2,S::ShaderWrite,S::ShaderWrite);
     }
     dispatch(5);
     if(queued){
         // Transmission has a separate indirect workload. Its invocations
         // address disjoint pixels but share counters and the world cache.
         buffer(3,S::ShaderWrite,S::IndirectArgument);
         buffer(0,S::ShaderWrite,S::ShaderWrite);
         buffer(4,S::ShaderWrite,S::ShaderWrite);
         dispatch(12,true);
         buffer(3,S::IndirectArgument,S::ShaderWrite);
     }
     cmd.writeTimestamp(f.timings,2,true);
     break;
   case Stage::tiles:
     if(queued)buffer(2,S::ShaderWrite,S::ShaderWrite);
     if(unsigned(pc.params0.z)&65536u)buffer(1,S::ShaderWrite,S::ShaderWrite);
     dispatch(6);
     if(unsigned(pc.params0.z)&65536u)buffer(1,S::ShaderWrite,S::ShaderWrite);
     if(queued)buffer(2,S::ShaderWrite,S::ShaderWrite);
     break;
   case Stage::reflection:
     if(compact)buffer(3,S::ShaderWrite,S::IndirectArgument);
     if(unsigned(pc.params0.z)&(12u|6144u|32768u))buffer(0,S::ShaderWrite,S::ShaderWrite);
     dispatch(3,compact);
     if(compact)buffer(3,S::IndirectArgument,S::ShaderWrite);
     cmd.writeTimestamp(f.timings,3,true);
     break;
   case Stage::denoise:
     if(native){
       const TextureBarrier distance{guides.specularDistance,initialized?S::ShaderWrite:S::Undefined,S::ShaderWrite};
       cmd.resourceBarrier(std::span{&distance,1},{});
       dispatch(8);
       native->encode(cmd,guides);
     }else{
#ifndef MGIP_FRONTIER_NRD
       const BufferBarrier history{filterHistory,initialized?S::ShaderWrite:S::Undefined,S::ShaderWrite};
       cmd.resourceBarrier({},std::span{&history,1});
       dispatch(7);
#else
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
     if(!source)dispatch(4);
     if(unsigned(constants.params0.z)&512u){
         // The direct lobe has been consumed by composite. Reuse its image.
         image(0,S::ShaderWrite,S::ShaderWrite);
         image(8,S::ShaderWrite,S::ShaderWrite);
         pc.params2={float(output.width),float(output.height),guides.jitterX,guides.jitterY};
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
     copy->blitTexture(blit);copy->copyBuffer(buffers[4],0,f.readback,0,128);cmd.endEncoding();
     buffer(4,S::TransferSrc,S::ShaderWrite);
     image(source,S::TransferSrc,S::ShaderWrite);
     break;
   }
   default: throw std::logic_error("Invalid Frontier stage");
   }
}
}
}
