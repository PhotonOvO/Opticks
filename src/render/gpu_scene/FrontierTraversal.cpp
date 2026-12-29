#include "FrontierTraversal.h"
#include "../../rhi/RHICommandBuffer.h"
#include "../resources/ArgumentTables.h"
#include "../resources/EmbeddedShaderLibrary.h"
#include "_autogen/shader.frontier_traversal.slang.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace demo {
using namespace rhi;
namespace {
struct Params {uint32_t count,phase,capacity,rowStride;FrontierTraversal::Projection view;};
static_assert(sizeof(Params)==96 && sizeof(FrontierTraversal::Node)==32 && sizeof(FrontierTraversal::State)==32);
void check(bool ok,const char* message) {
    if(!ok)throw std::runtime_error(message);
}
void upload(Device& device,BufferHandle handle,std::span<const std::byte> src) {
    void* target=device.mapBuffer(handle);
    check(target!=nullptr,"Cannot map traversal data");
    std::memcpy(target,src.data(),src.size());
    device.unmapBuffer(handle);
}
} // namespace

FrontierTraversal::FrontierTraversal(Device& dev,std::span<const Node> nodes,QueueClass lane)
    :device(dev) {
    check(!nodes.empty() && nodes.size()<=UINT32_MAX/sizeof(Node),"Traversal node count");
    count=uint32_t(nodes.size());
    bytes=32+count*8;
    for(uint32_t i=0;i<count;++i) {
        auto& n=nodes[i];
        check(n.group<=i && n.groupEnd>i && n.groupEnd<=count && n.child<=n.childEnd &&
              n.childEnd<=n.group && n.level<=3 && std::isfinite(n.error) && n.error>=0 &&
              (n.parent==UINT32_MAX || (n.parent>i && n.parent<count)),"Invalid traversal node");
    }
    try {
        queue=device.getQueue(lane);
        check(queue!=nullptr,"Traversal queue unavailable");
        allocator=device.createCommandAllocator(lane);
        cmd=allocator->createCommandBuffer();
        using Use=BufferUsageFlags;
        auto input=[&](uint64_t size,const char* name) {
            return device.createBuffer({.size=size,.usage=Use::storage,.memoryUsage=MemoryUsage::cpuToGpu,
                                        .allowArgumentTableBinding=true,.debugName=name});
        };
        graph=input(nodes.size_bytes(),"Frontier.DAG");
        state=input(count*sizeof(State),"Frontier.Residency");
        output=device.createBuffer({.size=bytes,.usage=Use::storage|Use::transferSrc,
                                    .allowArgumentTableBinding=true,.debugName="Frontier.Cut"});
        readback=device.createBuffer({.size=bytes,.usage=Use::transferDst,.memoryUsage=MemoryUsage::gpuToCpu,
                                      .debugName="Frontier.Feedback"});
        const std::array buffers{graph,state,output};
        std::array<ArgumentBinding,3> bindings{};
        std::array<ArgumentWrite,3> writes{};
        for(uint32_t i=0;i<3;++i) {
            check(!buffers[i].isNull(),"Traversal buffer allocation");
            bindings[i]={i,ArgumentType::storageBuffer,ShaderStage::compute};
            auto& w=writes[i];
            w.type=ArgumentType::storageBuffer;
            w.binding=i;
            w.buffer=buffers[i];
        }
        writes[2].accessIntent=ArgumentAccessIntent::readWrite;
        layout=device.createArgumentLayout({.bindings=bindings});
        table=device.createArgumentTable({.layout=layout});
        check(!readback.isNull() && !table.isNull(),"Traversal feedback table");
        device.updateArgumentTable(table,writes);
        library=loadEmbeddedSpirvLibrary(device,shader_frontier_traversal_slang,"Frontier.Traversal");
        const RootBindingDesc root{kPrimaryRootConstantsSlot,RootBindingKind::constants,ShaderStage::compute,sizeof(Params),4};
        const PipelineBindingSchemaStorage schema{std::span{&layout,1},std::span{&root,1}};
        pipeline=device.createComputePipeline({.shaderStage={ShaderStage::compute,library,"frontierTraverse"},
            .bindingSchema=schema.view(),.threadgroupSize={64,1,1}});
        check(!pipeline.isNull(),"Traversal kernel creation");
        upload(device,graph,std::as_bytes(nodes));
    } catch(...) {release();throw;}
}

void FrontierTraversal::release() {
    if(pending && !queue->isComplete(token))queue->wait(token);
    cmd.reset();
    allocator.reset();
    if(!pipeline.isNull())device.destroyPipeline(pipeline);
    if(!library.isNull())device.destroyShaderLibrary(library);
    if(!table.isNull())device.destroyArgumentTable(table);
    if(!layout.isNull())device.destroyArgumentLayout(layout);
    for(auto h:{readback,output,state,graph})if(!h.isNull())device.destroyBuffer(h);
}
FrontierTraversal::~FrontierTraversal(){release();}
uint64_t FrontierTraversal::bufferBytes() const {return count*(sizeof(Node)+sizeof(State))+2ull*bytes;}

SubmissionToken FrontierTraversal::submit(std::span<const State> input,uint32_t capacity) {
    return project(input,Projection{},capacity);
}

SubmissionToken FrontierTraversal::project(std::span<const State> input,const Projection& view,uint32_t capacity) {
    check(!pending && input.size()==count,"Traversal frame still in use or invalid residency");
    limit=std::min(count,capacity);
    upload(device,state,std::as_bytes(input));
    if(token.isValid())allocator->reset(token);
    cmd->begin(*allocator);
    cmd->beginEvent("Frontier.Traversal");
    using RS=ResourceState;
    const BufferBarrier before[]={{graph,RS::Undefined,RS::ShaderRead},{state,RS::Undefined,RS::ShaderRead},
        {output,token.isValid()?RS::TransferSrc:RS::Undefined,RS::ShaderWrite}};
    cmd->resourceBarrier({},before);
    const auto groups=(count+63u)/64u;
    const auto x=std::min(groups,65535u);
    for(uint32_t phase=0;phase<=4;++phase) {
        Params pc{count,phase,limit,x*64,view};
        auto* e=cmd->beginComputePass();
        e->setPipeline(pipeline);
        e->setArgumentTable(0,table);
        e->setRootConstants(kPrimaryRootConstantsSlot,std::as_bytes(std::span{&pc,1}));
        e->dispatch({x,(groups+x-1)/x,1});
        cmd->endEncoding();
        if(phase<4)cmd->barrier(StageFlags::compute,StageFlags::compute,HazardFlags::bufferWrites);
    }
    const BufferBarrier after[]={{output,RS::ShaderWrite,RS::TransferSrc}};
    cmd->resourceBarrier({},after);
    auto* copy=cmd->beginComputePass();
    copy->copyBuffer(output,0,readback,0,bytes);
    cmd->endEncoding();
    cmd->endEvent();
    cmd->end();
    CommandBuffer* list[]={cmd.get()};
    token=queue->submit({.commandBuffers=list});
    pending=token.isValid();
    check(pending,"Traversal submission failed");
    return token;
}

bool FrontierTraversal::poll(Feedback& result) {
    if(!pending || !queue->isComplete(token))return false;
    std::vector<uint32_t> words(bytes/4);
    const auto* data=device.mapBuffer(readback);
    check(data!=nullptr,"Traversal readback map failed");
    std::memcpy(words.data(),data,bytes);
    device.unmapBuffer(readback);
    pending=false;
    check(!words[6] && words[0] && words[2]<=count && words[3]<=count,"Invalid GPU traversal");
    result={};
    result.visits=words[0];result.fallbacks=words[1];
    result.maxError=std::bit_cast<float>(words[4]);
    result.overflow=words[5];
    const auto issued=std::min(words[2],limit);
    for(uint32_t i=0;i<count;++i) {
        auto tag=words[8+i];
        if(tag==1)result.selected.push_back(i);
        else if(tag==2)result.requests.push_back(i);
        else if(tag==3)result.refined.push_back(i);
        else check(tag==0,"Invalid GPU page state");
        const auto job=words[8+count+i];
        if(i<issued) {
            check(job<count && words[8+job]==2,"Invalid queue entry");
            result.queue.push_back(job);
        } else check(job==UINT32_MAX,"Queue overrun");
    }
    check(words[2]==result.requests.size() && words[3]==result.selected.size() &&
          words[2]-issued==result.overflow,"Inconsistent GPU traversal counts");
    return true;
}

FrontierTraversal::Feedback FrontierTraversal::wait() {
    check(pending,"No traversal in flight");
    if(!queue->isComplete(token))queue->wait(token);
    Feedback result;
    check(poll(result),"Unfinished traversal");
    return result;
}
} // namespace demo
