#pragma once
#include "../../rhi/RHIDevice.h"
#include <glm/glm.hpp>
#include <memory>
#include <vector>

namespace demo {

// One feedback slot. Readers can poll after submission, allowing rendering to
// overlap feedback from older cuts. No per-frame pipeline/table allocation.
class FrontierTraversal {
public:
    struct Node {
        uint32_t group,groupEnd,child,childEnd;
        uint32_t parent,level;
        float error;
        uint32_t mesh;
    };
    struct State {
        float tolerance{};
        uint32_t resident{};
        float scale{};
        uint32_t history{}; // GPU selection flags, zero for an independent cut
        glm::vec4 sphere{};
    };
    struct Projection {
        glm::mat4 clip{1.f};
        glm::vec4 factors{}; // focal pixels, horizontal/vertical plane lengths, pixel tolerance
    };
    struct Feedback {
        std::vector<uint32_t> selected,requests,queue,refined;
        float maxError{};
        uint32_t visits{},fallbacks{},overflow{};
    };
    FrontierTraversal(rhi::Device&,std::span<const Node>,rhi::QueueClass lane=rhi::QueueClass::graphics);
    ~FrontierTraversal();
    FrontierTraversal(const FrontierTraversal&)=delete;
    FrontierTraversal& operator=(const FrontierTraversal&)=delete;
    rhi::SubmissionToken submit(std::span<const State>,uint32_t capacity=UINT32_MAX);
    rhi::SubmissionToken project(std::span<const State>,const Projection&,uint32_t capacity=UINT32_MAX);
    bool poll(Feedback&);
    Feedback wait();
    uint64_t bufferBytes() const;
private:
    void release();
    rhi::Device& device;
    rhi::Queue* queue{};
    rhi::SubmissionToken token{};
    std::unique_ptr<rhi::CommandAllocator> allocator;
    std::unique_ptr<rhi::CommandBuffer> cmd;
    rhi::ArgumentLayoutHandle layout{};
    rhi::ArgumentTableHandle table{};
    rhi::ShaderLibraryHandle library{};
    rhi::PipelineHandle pipeline{};
    rhi::BufferHandle graph{},state{},output{},readback{};
    uint32_t count{},limit{},bytes{};
    bool pending{};
};
} // namespace demo
