#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace demo
{
enum class HMobileTier : uint8_t { sustainable, reduced, hot, critical };

constexpr float hmobileContentRatio(HMobileTier tier, float ceiling)
{
    constexpr float scales[]{0.75f, 0.67f, 0.60f, 0.55f};
    return ceiling > 0 ? std::min(1.f, scales[std::min(3, int(tier))] / ceiling) : 1.f;
}

struct HMobileBudget
{
    uint32_t probes;
    float history;
    bool multiBounce;
};

constexpr HMobileBudget hmobileBudget(HMobileTier tier)
{
    switch (tier)
    {
    case HMobileTier::sustainable: return {96, 0.90f, true};
    case HMobileTier::reduced: return {72, 0.92f, true};
    case HMobileTier::hot: return {48, 0.94f, false};
    default: return {24, 0.95f, false};
    }
}

// Call once per second. Pass zero for missing timing, never for a measured idle frame.
class HMobilePerformance
{
    int level{};
    unsigned overloaded{}, stable{};
public:
    HMobileTier tier() const { return static_cast<HMobileTier>(level); }

    HMobileTier sample(int thermal, double fps, double gpuSpanMs)
    {
        const int floor = std::clamp(thermal, 0, 3);
        const bool gpu = std::isfinite(gpuSpanMs) && gpuSpanMs > 0;
        if (floor > level)
        {
            level = floor;
            overloaded = stable = 0;
        }
        else if ((fps > 0 && fps < 58.5) || (gpu && gpuSpanMs > 13.0))
        {
            stable = 0;
            if (++overloaded >= 3)
            {
                level = std::min(3, level + 1);
                overloaded = 0;
            }
        }
        else
        {
            overloaded = 0;
            if (fps >= 59.5 && (!gpu || gpuSpanMs < 11.0) && level > floor)
            {
                if (++stable >= 30)
                {
                    --level;
                    stable = 0;
                }
            }
            else stable = 0;
        }
        return tier();
    }
};
}
