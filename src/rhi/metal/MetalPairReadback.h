#pragma once

#include "MetalCommon.h"

#include <Metal/Metal.hpp>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace demo::rhi::metal {

// Opt-in diagnostics for the native Viewer. Only the presenter thread
// touches this buffer. Capture the two drawable textures *after* the UI
// composite so stale overlays and duplicate interpolation are observable.
class MetalPairReadback final
{
public:
  bool enabled() const noexcept { return folder && *folder; }

  void encode(MTL::Device* device, MTL4::CommandBuffer* command, MTL::Texture* drawable, bool second)
  {
    if(!second) mask = 0;
    const size_t w = drawable->width(), h = drawable->height();
    if(drawable->pixelFormat() != MTL::PixelFormatBGRA8Unorm || !w || !h)
      return;
    if(!second && (!buffer || !residency || w != width || h != height))
    {
      width = w;
      height = h;
      stride = (4 * width + 255) & ~size_t(255);
      residency.reset();
      buffer.reset(device->newBuffer(2 * stride * height, MTL::ResourceStorageModeShared));
      auto desc = NS::TransferPtr(MTL::ResidencySetDescriptor::alloc()->init());
      residency.reset(device->newResidencySet(desc.get(), nullptr));
      if(!buffer || !residency) return;
      residency->addAllocation(buffer.get());
      residency->commit();
    }
    if(!buffer || !residency || w != width || h != height) return;
    command->useResidencySet(residency.get());
    auto* encoder = command->computeCommandEncoder();
    encoder->barrierAfterQueueStages(MTL::StageAll, MTL::StageBlit, MTL4::VisibilityOptionDevice);
    const size_t bytes = stride * height;
    encoder->copyFromTexture(drawable, 0, 0, MTL::Origin(0, 0, 0), MTL::Size(width, height, 1),
                             buffer.get(), second ? bytes : 0, stride, bytes);
    encoder->endEncoding();
    mask |= second ? 2u : 1u;
  }

  void save(uint64_t frame, MTL::SharedEvent* consumed, uint64_t signal)
  {
    // This extra wait and all disk I/O are excluded from timing runs.
    // On timeout, stop using the staging buffer for the rest of this run.
    const bool complete = consumed->waitUntilSignaledValue(signal, 5000);
    bool saved = false;
    if(complete && mask == 3)
    {
      const auto path = std::string(folder) + "/pair-" + std::to_string(frame) + ".bgra";
      if(auto* file = std::fopen(path.c_str(), "wbx"))
      {
        saved = std::fwrite(buffer->contents(), 2 * stride * height, 1, file) == 1;
        saved = std::fclose(file) == 0 && saved;
      }
    }
    std::fprintf(stderr, "[FrontierPair] frame=%llu width=%zu height=%zu stride=%zu saved=%d\n",
                 static_cast<unsigned long long>(frame), width, height, stride, int(saved));
    if(!complete) folder = nullptr;
    mask = 0;
  }

private:
  const char* folder = std::getenv("MGIP_FRONTIER_PAIR_CAPTURE");
  MetalUniquePtr<MTL::Buffer> buffer;
  MetalUniquePtr<MTL::ResidencySet> residency;
  size_t width{}, height{}, stride{};
  unsigned mask{};
};

} // namespace demo::rhi::metal
