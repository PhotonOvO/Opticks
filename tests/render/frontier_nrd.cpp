#include "../../src/render/renderer/GPURuntime.h"
#include "../../src/render/features/FrontierHybridRT/FrontierNrd.h"
#include "../../src/rhi/RHICommandBuffer.h"
#include "../../src/rhi/RHIFactory.h"
#include <cstdio>
#include <cstring>
#include <glm/ext/matrix_clip_space.hpp>
#include <stdexcept>

using namespace demo::rhi;
using demo::frontier::FrontierNrd;
using R = nrd::ResourceType;
static void exercise(demo::GPURuntime &runtime) {
  auto &d = runtime.device();
  auto &frames = runtime.frameScheduler;
  FrontierNrd::Inputs inputs;
  FrontierNrd filter(d);
  filter.initialize(128, 64);
  nrd::CommonSettings s{};
  s.rectSize[0] = s.rectSizePrev[0] = s.resourceSize[0] =
      s.resourceSizePrev[0] = 128;
  s.rectSize[1] = s.rectSizePrev[1] = s.resourceSize[1] =
      s.resourceSizePrev[1] = 64;
  const auto projection = glm::perspectiveRH_ZO(1.f, 2.f, .1f, 100.f);
  const glm::mat4 view(1.f);
  std::memcpy(s.viewToClipMatrix, &projection, 64);
  std::memcpy(s.viewToClipMatrixPrev, &projection, 64);
  std::memcpy(s.worldToViewMatrix, &view, 64);
  std::memcpy(s.worldToViewMatrixPrev, &view, 64);
  s.timeDeltaBetweenFrames = 16.f;
  for (auto type :
       {R::IN_VIEWZ, R::IN_MV, R::IN_NORMAL_ROUGHNESS,
        R::IN_DIFF_RADIANCE_HITDIST, R::IN_SPEC_RADIANCE_HITDIST,
        R::OUT_DIFF_RADIANCE_HITDIST, R::OUT_SPEC_RADIANCE_HITDIST}) {
    const auto f = type == R::IN_VIEWZ ? TextureFormat::r32Sfloat
                                       : TextureFormat::rgba16Sfloat;
    auto &t = inputs[type];
    t.image = d.createTexture({.format = f,
                               .usage = TextureUsageFlags::storage |
                                        TextureUsageFlags::sampled |
                                        TextureUsageFlags::colorAttachment |
                                        TextureUsageFlags::transferDst |
                                        TextureUsageFlags::transferSrc,
                               .extent = {128, 64, 1}});
    t.view = d.createTextureView({t.image, f});
  }
  constexpr unsigned bytes = 128 * 64 * 8;
  const auto staging = d.createBuffer({.size = 2 * bytes,
                                       .usage = BufferUsageFlags::transferDst,
                                       .memoryUsage = MemoryUsage::gpuToCpu});
  for (unsigned i = 0; i < 3; ++i) {
    s.frameIndex = i;
    if (i == 2)
      s.accumulationMode = nrd::AccumulationMode::CLEAR_AND_RESTART;
    filter.prepare(s, inputs);
    auto &cmd = frames.beginFrame();
    if (!i)
      for (auto &[type, t] : inputs) {
        ClearColorValue value{0, 0, 0, 0};
        if (type == R::IN_VIEWZ)
          value.r = 2;
        if (type == R::IN_NORMAL_ROUGHNESS)
          value = {.5f, .5f, .75f, 0};
        if (type == R::IN_DIFF_RADIANCE_HITDIST ||
            type == R::IN_SPEC_RADIANCE_HITDIST)
          value = {.5f, 0, 0, .25f};
        cmd.clearColorTexture(t.image, {}, value);
      }
    filter.record(cmd);
    const auto token = frames.submitFrame(cmd);
    filter.finish(frames.queue(), token);
    if (!token.isValid())
      throw std::runtime_error("REBLUR submit failed");
    frames.waitForFrame(0);
    auto &copy = frames.beginFrame();
    unsigned offset = 0;
    for (auto type :
         {R::OUT_DIFF_RADIANCE_HITDIST, R::OUT_SPEC_RADIANCE_HITDIST}) {
      auto &t = inputs.at(type);
      TextureBarrier b{t.image, t.state, ResourceState::TransferSrc};
      copy.resourceBarrier(std::span{&b, 1}, {});
      copy.beginComputePass()->copyTextureToBuffer(
          {.buffer = staging,
           .bufferOffset = offset,
           .texture = t.image,
           .aspect = TextureAspect::color,
           .width = 128,
           .height = 64,
           .depth = 1});
      copy.endEncoding();
      std::swap(b.before, b.after);
      copy.resourceBarrier(std::span{&b, 1}, {});
      offset += bytes;
    }
    if (!frames.submitFrame(copy).isValid())
      throw std::runtime_error("NRD copy failed");
    frames.waitForFrame(0);
    auto result = d.mapBufferRange(staging, {.size = 2 * bytes,
                                             .mode = BufferMapMode::read,
                                             .invalidateBeforeRead = true});
    if (!result.succeeded())
      throw std::runtime_error("NRD map failed");
    const auto *pixels = static_cast<const uint16_t *>(result.value.data);
    bool ok = true;
    for (unsigned j = 0; j < bytes; ++j)
      ok &= (pixels[j] & 0x7c00) != 0x7c00;
    for (unsigned channel : {0u, bytes / 2}) {
      const auto value = pixels[channel + (32 * 128 + 64) * 4];
      std::printf("REBLUR center half=0x%04x\n", unsigned(value));
      ok &= value >= 0x37f0 && value <= 0x3810;
    }
    d.unmapBuffer(staging);
    if (!ok)
      throw std::runtime_error(
          "REBLUR constant radiance mismatch or nonfinite output");
    std::printf("REBLUR frame=%u dispatches=%u\n", i, filter.dispatchCount());
  }
  d.destroyBuffer(staging);
  for (auto &[type, t] : inputs) {
    d.destroyTextureView(t.view);
    d.destroyTexture(t.image);
  }
}
int main() {
  demo::GPURuntime runtime;
  try {
    DeviceCreateInfo info{};
    info.enableValidationLayers = true;
    info.enablePresentation = false;
#ifdef DEMO_METAL_NRD
    runtime.initOwned(createDevice(BackendType::metal), info, 1);
#else
    runtime.initOwned(createDevice(BackendType::d3d12), info, 1);
#endif
    exercise(runtime);
    runtime.shutdown();
    return 0;
  } catch (const std::exception &e) {
    std::fprintf(stderr, "Frontier NRD failed: %s\n", e.what());
    runtime.shutdown();
    return 1;
  }
}
