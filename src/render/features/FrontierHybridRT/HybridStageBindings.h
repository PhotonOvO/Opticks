#pragma once
#include "HybridStagePass.h"
#include "FrontierNrd.h"
#include <glm/glm.hpp>

namespace demo::hybrid {
using rhi::ArgumentTableHandle;
using rhi::QueryPoolHandle;
using rhi::SubmissionToken;
using FilterRt=frontier::FrontierNrd;
using Resource=nrd::ResourceType;
inline constexpr Resource signals[]={
 Resource::IN_DIFF_RADIANCE_HITDIST,Resource::IN_SPEC_RADIANCE_HITDIST,
 Resource::IN_NORMAL_ROUGHNESS,Resource::IN_VIEWZ,Resource::IN_MV,
 Resource::OUT_DIFF_RADIANCE_HITDIST,Resource::OUT_SPEC_RADIANCE_HITDIST};

struct Constants {
 glm::vec4 position,forward,right,sun,color,params0,params1,extent,params2;
 glm::mat4 inverse;
 glm::vec4 params3;
};
static_assert(sizeof(Constants)==224 && offsetof(Constants,inverse)==144);

struct FrameSlot {
 ArgumentTableHandle srv{},uav{},compact{},sampler{};
 QueryPoolHandle timings{};
 BufferHandle readback{};
 SubmissionToken token{};
 uint64_t frame{};
};

// Borrowed only during synchronous recording. The feature owns the view and frame slots.
struct StageBindings {
    const FrameSlot& slot;
    const Constants& constants;
    rhi::PipelineHandle pipeline;
    rhi::Extent2D size;
    bool initialized;
    const std::array<FilterRt::Texture,12>& images;
    const std::array<BufferHandle,6>& buffers;
    FilterRt& filter;
    FilterRt::Inputs& inputs;
};
void recordStage(HybridStagePass::Stage, const PassContext&, TextureHandle, bool, StageBindings);
}
