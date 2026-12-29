#pragma once

#include <cmath>
#include <cstdint>
#include <limits>

namespace demo::rhi {

// A pair of nearly simultaneous GPU and host clock samples for one queue.
// Host ticks use a common monotonic clock, even if GPU tick rates differ.
struct TimestampCalibration
{
  uint64_t gpu{}, host{}, frequency{};
};

struct TimestampCorrelation
{
  enum class Mode { shared, calibrated, unavailable };
  Mode mode{Mode::shared};
  TimestampCalibration source{}, graphics{};
  uint64_t hostFrequency{};

  // Return graphics queue ticks. Subtract integer origins before converting
  // to floating point so a short interval survives a large absolute clock.
  [[nodiscard]] bool toGraphics(uint64_t tick, uint64_t& result) const noexcept
  {
    if(mode == Mode::shared)
    {
      result = tick;
      return true;
    }
    if(mode != Mode::calibrated || !hostFrequency || !source.frequency || !graphics.frequency)
      return false;
    const auto delta = [](uint64_t a, uint64_t b) {
      return a >= b ? static_cast<double>(a - b) : -static_cast<double>(b - a);
    };
    const double offset = std::round(
        delta(tick, source.gpu) * static_cast<double>(graphics.frequency) / static_cast<double>(source.frequency)
        + delta(source.host, graphics.host) * static_cast<double>(graphics.frequency) / static_cast<double>(hostFrequency));
    if(!(std::abs(offset) < 0x1p64))
      return false;
    const uint64_t distance = static_cast<uint64_t>(std::abs(offset));
    if(offset < 0)
    {
      if(distance > graphics.gpu) return false;
      result = graphics.gpu - distance;
    }
    else
    {
      if(distance > (std::numeric_limits<uint64_t>::max)() - graphics.gpu) return false;
      result = graphics.gpu + distance;
    }
    return true;
  }
};

}  // namespace demo::rhi
