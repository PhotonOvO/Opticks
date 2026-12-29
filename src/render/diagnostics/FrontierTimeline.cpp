#include "FrontierTimeline.h"
#include "../../rhi/RHICommandBuffer.h"
#include "../../rhi/RHIDevice.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <exception>
#include <optional>
#include <string>
#include <vector>

namespace demo::frontier_trace {
namespace {
thread_local Timeline* current{};
using Lane=rhi::QueueClass;
using Pool=rhi::QueryPoolHandle;
using Range=std::pair<uint64_t,uint64_t>;
constexpr uint32_t chunk=64;
constexpr uint32_t none=~0u;
uint64_t clockNs(){
    using namespace std::chrono;
    return uint64_t(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}
const char* laneName(Lane l){
    return l==Lane::graphics?"graphics":l==Lane::compute?"compute":"transfer";
}
uint64_t covered(std::vector<Range>& windows){
    std::sort(windows.begin(),windows.end());
    uint64_t count=0,last=0;
    for(auto [a,b]:windows){
        if(b>last)count+=b-std::max(last,a);
        last=std::max(b,last);
    }
    return count;
}
struct Block {
    Pool pool{};
    rhi::CommandBuffer* recording{};
    Lane lane{};
    uint32_t used{};
    std::array<uint64_t,2*chunk> pairs{};
};
struct Event {
    std::string label;
    uint64_t begin{},end{};
    bool gpu{};
    Lane lane{};
    uint32_t block{none},first{};
};
struct Frame {
    uint64_t id{},graphId{~0ull},hybridId{~0ull};
    uint32_t slot{none};
    rhi::SubmissionToken output{};
    // Keep the recording frame's clock anchors until its queries retire.
    std::array<std::optional<rhi::TimestampCorrelation>,3> clocks{};
    std::vector<Event> events;
    std::vector<Block> blocks;
    std::vector<std::pair<rhi::Queue*,rhi::SubmissionToken>> retire;
    bool complete(bool wait)const{
        for(auto [q,token]:retire){
            if(q->isComplete(token))continue;
            if(!wait)return false;
            q->wait(token);
        }
        return true;
    }
};
}

struct Timeline::State {
    rhi::Device* device{};
    Frame frame{};
    std::deque<Frame> pending;
    std::vector<std::pair<Pool,Lane>> free;
    uint64_t serial{};
    double period{};
    std::array<bool,3> cannotAllocate{};
    bool forceMissing=std::getenv("MGIP_FRONTIER_TRACE_NO_TIMESTAMPS")!=nullptr;

    void timestamp(Event& e,rhi::CommandBuffer& cmd){
        if(!device || period<=0 || forceMissing)return;
        const auto lane=static_cast<size_t>(e.lane);
        auto& clock=frame.clocks.at(lane);
        if(!clock){
            auto* queue=device->getQueue(e.lane);
            if(queue && queue->info().capabilities.supportsTimestamps)
                clock=device->timestampCorrelation(e.lane);
            else
                clock=rhi::TimestampCorrelation{.mode=rhi::TimestampCorrelation::Mode::unavailable};
        }
        if(clock->mode==rhi::TimestampCorrelation::Mode::unavailable)return;
        auto& blocks=frame.blocks;
        for(uint32_t i=uint32_t(blocks.size());i>0;--i){
            auto& b=blocks[i-1];
            if(b.lane==e.lane && b.used<chunk){e.block=i-1;b.recording=&cmd;break;}
        }
        if(e.block==none){
            Pool pool{};
            for(auto it=free.begin();it!=free.end();++it){
                if(it->second==e.lane){pool=it->first;free.erase(it);break;}
            }
            if(pool.isNull() && !cannotAllocate[lane]){
                try { pool=device->createTimestampPool(e.lane,chunk); }
                catch(const std::runtime_error& e){
                    cannotAllocate[lane]=true;
                    std::fprintf(stderr,"[FrontierTrace] timestamp allocation unavailable: %s\n",e.what());
                }
            }
            if(pool.isNull())return;
            e.block=uint32_t(blocks.size());
            blocks.push_back({pool,&cmd,e.lane});
            // Never reset a pool a second time while a previous command
            // buffer using it might still be on the GPU.
            cmd.resetQueryPool(pool,0,chunk);
        }
        auto& b=blocks[e.block];
        e.first=b.used;
        b.used+=2;
        cmd.writeTimestamp(b.pool,e.first,false);
    }

    void emit(Frame& f){
        for(auto& b:f.blocks){
            auto values=std::span{b.pairs}.first(b.used*2);
            if(b.recording || !device->getQueryPoolResultsWithAvailability(b.pool,0,values))
                std::fill(values.begin(),values.end(),0);
            free.emplace_back(b.pool,b.lane);
        }
        for(size_t i=0;i<f.clocks.size();++i){
            if(!f.clocks[i])continue;
            const auto& c=*f.clocks[i];
            const auto name=c.mode==rhi::TimestampCorrelation::Mode::shared?"shared":
                            c.mode==rhi::TimestampCorrelation::Mode::calibrated?"calibrated":"unavailable";
            std::fprintf(stderr,"[FrontierClock] frame=%llu queue=%s mode=%s source_gpu=%llu source_host=%llu source_hz=%llu graphics_gpu=%llu graphics_host=%llu graphics_hz=%llu host_hz=%llu\n",
                (unsigned long long)f.id,laneName(static_cast<Lane>(i)),name,
                (unsigned long long)c.source.gpu,(unsigned long long)c.source.host,(unsigned long long)c.source.frequency,
                (unsigned long long)c.graphics.gpu,(unsigned long long)c.graphics.host,(unsigned long long)c.graphics.frequency,
                (unsigned long long)c.hostFrequency);
        }
        std::vector<Range> graphics,compute,graphWindows;
        unsigned missing=0,queries=0;
        uint64_t left=~0ull,right=0;
        bool presented=false;
        for(auto& e:f.events){
            uint64_t a=0,b=0,rawA=0,rawB=0;
            bool valid=false;
            if(e.gpu){
                ++queries;
                if(e.block!=none){
                    const auto* p=f.blocks[e.block].pairs.data()+e.first*2;
                    const auto& clock=*f.clocks[static_cast<size_t>(e.lane)];
                    rawA=p[0];rawB=p[2];
                    if(p[1] && p[3] && rawB>=rawA &&
                       clock.toGraphics(rawA,a) && clock.toGraphics(rawB,b) && b>=a){
                        valid=true;
                        // Only top-level queue intervals count towards graph
                        // latency. Nested passes and setup uploads stay separate.
                        if(e.label=="graph" || e.lane==Lane::compute){
                            (e.lane==Lane::compute?compute:graphics).emplace_back(a,b);
                            graphWindows.emplace_back(a,b);
                            left=std::min(left,a);right=std::max(right,b);
                        }
                    }
                }
                if(!valid)a=b=0;
                missing+=!valid;
            }
            if(e.label=="present")presented=true;
            for(char& c:e.label)if(c==' ' || c=='\n' || c=='\t')c='_';
            std::fprintf(stderr,"[FrontierSpan] frame=%llu stage=%s queue=%s start=%llu end=%llu valid=%d cpu_ns=%llu raw_start=%llu raw_end=%llu\n",
               (unsigned long long)f.id,e.label.c_str(),e.gpu?laneName(e.lane):"cpu",
               (unsigned long long)a,(unsigned long long)b,int(valid),
               (unsigned long long)(e.end>e.begin?e.end-e.begin:0),
               (unsigned long long)rawA,(unsigned long long)rawB);
        }
        const auto busy=covered(graphWindows);
        const auto overlap=covered(graphics)+covered(compute)-busy;
        const double scale=period*1.e-6;
        std::fprintf(stderr,"[FrontierTimeline] frame=%llu graph=%lld hybrid=%lld slot=%u token=%llu retired_at=%llu period_ns=%.9f queries=%u missing=%u graphics=%zu async=%zu span_ms=%.6f covered_ms=%.6f overlap_ms=%.6f present=%d\n",
            (unsigned long long)f.id,(long long)f.graphId,(long long)f.hybridId,f.slot,
            (unsigned long long)f.output.value,(unsigned long long)serial,period,queries,missing,
            graphics.size(),compute.size(),right>left?(right-left)*scale:0.,busy*scale,overlap*scale,int(presented));
    }
    void collect(bool wait){
        while(!pending.empty() && pending.front().complete(wait)){
            emit(pending.front());
            pending.pop_front();
        }
    }
};

Timeline::Timeline(){
    const auto* enabled=std::getenv("MGIP_FRONTIER_TIMELINE");
    if(enabled && *enabled=='1')state=std::make_unique<State>();
}
Timeline::~Timeline(){shutdown();}
void Timeline::shutdown(){
    if(!state)return;
    if(state->device && (!state->pending.empty() || !state->free.empty() || !state->frame.blocks.empty())){
        state->collect(true);
        state->frame.complete(true);
        for(auto& b:state->frame.blocks)state->device->destroyQueryPool(b.pool);
        for(auto p:state->free)state->device->destroyQueryPool(p.first);
    }
    state.reset();
}
Binding::Binding(Timeline& tape,bool enable):previous(current){
    if(!enable)current=nullptr;
    else if(!current && tape.state)current=&tape;
}
Binding::~Binding(){current=previous;}
void device(rhi::Device& d){
    if(!current)return;
    auto& t=*current->state;
    if(t.device && t.device!=&d)throw std::logic_error("Mixed devices in one Frontier timeline");
    t.device=&d;
    t.period=d.getTimestampPeriodNs();
}
void graph(uint64_t frame,uint32_t slot){
    if(!current)return;
    auto& f=current->state->frame;
    f.graphId=frame;f.slot=slot;
}
void hybrid(uint64_t frame){
    if(current)current->state->frame.hybridId=frame;
}
void submitted(rhi::Queue& queue,rhi::SubmissionToken token,rhi::CommandBuffer& cmd){
    if(!current || !token.isValid())return;
    auto& f=current->state->frame;
    for(auto& b:f.blocks)if(b.recording==&cmd)b.recording=nullptr;
    f.retire.emplace_back(&queue,token);
}
void finish(rhi::SubmissionToken token){
    if(!current)return;
    auto& t=*current->state;
    t.frame.id=t.serial++;
    t.frame.output=token;
    t.pending.push_back(std::move(t.frame));
    t.frame=Frame{};
    t.collect(false);
}
uint64_t nextFrame(){return current?current->state->serial:0;}
Span::Span(std::string_view label,rhi::CommandBuffer* cmd,Lane lane){begin(label,cmd,lane);}
Span::~Span(){if(!std::uncaught_exceptions())end();}
void Span::begin(std::string_view label,rhi::CommandBuffer* cmd,Lane lane){
    if(!current)return;
    end();
    owner=current;
    command=cmd;
    auto& t=*owner->state;
    index=uint32_t(t.frame.events.size());
    auto& e=t.frame.events.emplace_back();
    e.label=label;e.lane=lane;e.begin=clockNs();e.gpu=cmd!=nullptr;
    if(cmd)t.timestamp(e,*cmd);
}
void Span::end(){
    if(!owner)return;
    auto& f=owner->state->frame;
    auto& e=f.events.at(index);
    if(command && e.block!=none)command->writeTimestamp(f.blocks[e.block].pool,e.first+1,true);
    e.end=clockNs();
    owner=nullptr;
}
}
