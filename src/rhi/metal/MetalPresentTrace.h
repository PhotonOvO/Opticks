#pragma once

#include <Metal/MTLDrawable.hpp>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>

namespace demo::rhi::metal {

// Optional native window diagnostics. The display callback can outlive both
// the swapchain and its render thread. Never retain the drawable or window.
class MetalPresentTrace final : public std::enable_shared_from_this<MetalPresentTrace>
{
public:
  enum class Kind { rendered, interpolated, duplicate };

  void observe(MTL::Drawable* drawable, uint64_t frame, Kind kind)
  {
    {
      std::lock_guard lock(mutex);
      ++pending;
    }
    drawable->addPresentedHandler([trace = shared_from_this(), frame, kind](MTL::Drawable* presented) {
      const char* name = kind == Kind::rendered ? "rendered" :
                         kind == Kind::interpolated ? "interpolated" : "duplicate";
      // A dropped drawable has a zero timestamp. Keep the sample.
      std::lock_guard lock(trace->mutex);
      std::fprintf(stderr, "[FrontierDrawable] frame=%llu kind=%s id=%llu seconds=%.9f\n",
                   static_cast<unsigned long long>(frame), name,
                   static_cast<unsigned long long>(presented->drawableID()), presented->presentedTime());
      if(!--trace->pending) trace->done.notify_one();
    });
  }

  void drain()
  {
    std::unique_lock lock(mutex);
    if(!done.wait_for(lock, std::chrono::seconds(5), [&] { return !pending; }))
      std::fprintf(stderr, "[FrontierDrawable] timeout pending=%u\n", pending);
  }

private:
  std::mutex mutex;
  std::condition_variable done;
  unsigned pending{};
};

} // namespace demo::rhi::metal
