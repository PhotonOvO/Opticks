#pragma once
#include "HybridStagePass.h"
#if defined(MGIP_FRONTIER_NRD)
#include "FrontierNrd.h"
#else
#include "../../../rhi/RHIDevice.h"
#endif
#include <glm/glm.hpp>

namespace demo::hybrid {
using rhi::ArgumentTableHandle;
using rhi::QueryPoolHandle;
using rhi::SubmissionToken;
#if defined(MGIP_FRONTIER_NRD)
using FilterRt=frontier::FrontierNrd;
using Resource=nrd::ResourceType;
inline constexpr Resource signals[]={
 Resource::IN_DIFF_RADIANCE_HITDIST,Resource::IN_SPEC_RADIANCE_HITDIST,
 Resource::IN_NORMAL_ROUGHNESS,Resource::IN_VIEWZ,Resource::IN_MV,
 Resource::OUT_DIFF_RADIANCE_HITDIST,Resource::OUT_SPEC_RADIANCE_HITDIST};

using SignalTexture = FilterRt::Texture;
inline constexpr const char* filterName="REBLUR_DIFFUSE_SPECULAR";
#ifdef DEMO_FRONTIER_METAL_HYBRID
inline constexpr uint32_t numUavs=19;
#else
inline constexpr uint32_t numUavs=18;
#endif
#else
struct SignalTexture {
    rhi::TextureHandle image{};
    rhi::TextureViewHandle view{};
};
inline constexpr const char* filterName="MetalTemporalBilateral";
inline constexpr uint32_t numUavs=20;
#endif

struct Constants {
 glm::vec4 position,forward,right,sun,color,params0,params1,extent,params2;
 glm::mat4 inverse;
 glm::vec4 params3;
};
static_assert(sizeof(Constants)==224 && offsetof(Constants,inverse)==144);

struct FrameSlot {
 ArgumentTableHandle srv{},uav{},compact{},sampler{};
 rhi::BufferHandle previousInstances{};
 size_t poseCapacity{};
 QueryPoolHandle timings{},graphTimings{};
 BufferHandle readback{};
 SubmissionToken token{};
 uint64_t frame{},graphFrame{},budgetVersion{},allocatedBytes{};
 uint32_t pressure{},sampleLimit{};
 float resolution{1};
 bool staticCoverage{};
};

struct HybridKernels {
    enum Index : unsigned { common, wave, rays, temporal, spatial, validate, count };
    std::array<rhi::PipelineHandle,count> handles{};
    bool singleEntry{true};
    rhi::PipelineHandle select(unsigned stage) const;
};

// Borrowed only during synchronous recording. The feature owns the view and frame slots.
struct StageBindings {
    rhi::Device::TemporalDenoiser* native;
    const rhi::Device::DenoiseInputs& guides;
    const FrameSlot& slot;
    const Constants& constants;
    const HybridKernels& kernels;
    rhi::Extent2D size,output;
    bool initialized;
    const std::array<SignalTexture,12>& images;
    const std::array<BufferHandle,6>& buffers;
#if defined(MGIP_FRONTIER_NRD)
    FilterRt& filter;
    FilterRt::Inputs& inputs;
#else
    BufferHandle filterHistory;
#endif
};
void recordStage(HybridStagePass::Stage, const PassContext&, TextureHandle, bool, StageBindings);
}
