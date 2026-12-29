#pragma once
#include "../../rhi/RHIQueue.h"
#include <cstdint>
#include <memory>
#include <string_view>

namespace demo::rhi { class Device; }
namespace demo::frontier_trace {

// Opt in with MGIP_FRONTIER_TIMELINE=1. One owner per render session.
// Instruments a recording thread only. All command buffers are retired by
// their actual queue token, including uploads before the first graph.
class Timeline {
public:
    Timeline();
    ~Timeline();
    Timeline(const Timeline&)=delete;
    void shutdown();
private:
    struct State;
    std::unique_ptr<State> state;
    friend struct Binding;
    friend struct Span;
    friend void device(rhi::Device&);
    friend void graph(uint64_t,uint32_t);
    friend void hybrid(uint64_t);
    friend void submitted(rhi::Queue&,rhi::SubmissionToken,rhi::CommandBuffer&);
    friend void finish(rhi::SubmissionToken);
    friend uint64_t nextFrame();
};

// A host binding includes scene uploads and edits. A renderer used outside
// that host can bind its own tape for the duration of record().
struct Binding {
    explicit Binding(Timeline&,bool enable=true);
    ~Binding();
    Binding(const Binding&)=delete;
private:
    Timeline* previous;
};
struct Span {
    Span()=default;
    explicit Span(std::string_view label,rhi::CommandBuffer* cmd=nullptr,
                  rhi::QueueClass lane=rhi::QueueClass::graphics);
    ~Span();
    Span(const Span&)=delete;
    void begin(std::string_view label,rhi::CommandBuffer* cmd=nullptr,
               rhi::QueueClass lane=rhi::QueueClass::graphics);
    void end();
private:
    Timeline* owner{};
    rhi::CommandBuffer* command{};
    uint32_t index{};
};
void device(rhi::Device&);
void graph(uint64_t frame,uint32_t slot);
void hybrid(uint64_t frame);
void submitted(rhi::Queue&,rhi::SubmissionToken,rhi::CommandBuffer&);
void finish(rhi::SubmissionToken);
uint64_t nextFrame();
}
