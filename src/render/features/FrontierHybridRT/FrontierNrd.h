#pragma once
#include "../../../rhi/RHIDevice.h"
#include "../../../rhi/RHIQueue.h"
#include "../../../rhi/RHIStageBarrier.h"
#include <NRD.h>
#include <map>
#include <vector>

namespace demo::frontier {
// One instance per view. Keep Inputs alive through finish and their textures
// through completion.
class FrontierNrd final {
public:
  struct Texture {
    rhi::TextureHandle image{};
    rhi::TextureViewHandle view{};
    rhi::ResourceState state{};
  };
  using Inputs = std::map<nrd::ResourceType, Texture>;
  explicit FrontierNrd(rhi::Device &);
  ~FrontierNrd();
  FrontierNrd(const FrontierNrd &) = delete;
  FrontierNrd &operator=(const FrontierNrd &) = delete;
  void initialize(uint16_t width, uint16_t height);
  void prepare(nrd::CommonSettings, Inputs &, unsigned slot = 0);
  void record(rhi::CommandBuffer &);
  void finish(rhi::Queue &, rhi::SubmissionToken);
  rhi::ResourceState preparedState(Texture& texture) const {
    const auto it=proposed.find(&texture);
    return it!=proposed.end()?it->second:texture.state;
  }
  unsigned dispatchCount() const { return count; }

private:
#ifdef DEMO_METAL_NRD
  static constexpr unsigned tableCount = 4;
#else
  static constexpr unsigned tableCount = 2;
#endif
  struct Pipeline {
    rhi::ShaderLibraryHandle library{};
    rhi::ArgumentLayoutHandle layouts[tableCount]{};
    rhi::PipelineHandle handle{};
  };
  struct Dispatch {
    Pipeline *pipeline{};
    rhi::ArgumentTableHandle tables[tableCount]{};
    rhi::BufferHandle constants{};
    uint32_t x{}, y{};
    std::vector<rhi::TextureBarrier> barriers;
    std::vector<rhi::ArgumentWrite> writes;
  };
  Pipeline &pipeline(uint32_t);
  rhi::Device &d;
  rhi::Queue *queue{};
  rhi::SubmissionToken token{};
  static constexpr nrd::Identifier id = 1;
  nrd::Instance *instance{};
  rhi::SamplerHandle samplers[2]{};
  std::vector<Texture> permanent, transient;
  std::vector<Pipeline> pipelines;
  struct Slot {
    rhi::SubmissionToken last{};
    std::vector<Dispatch> dispatches;
  };
  Slot slots[3];
  unsigned currentSlot{};
  std::map<Texture *, rhi::ResourceState> proposed;
  uint16_t width{}, height{};
  uint32_t count{};
  bool pending{}, recorded{}, reset{true};
};
} // namespace demo::frontier
