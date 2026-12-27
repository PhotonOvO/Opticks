#pragma once
#include <algorithm>
#include <cmath>

namespace demo {
// Feedback in two-second windows. Resizing invalidates temporal history, so
// require sustained pressure, and substantially more headroom to recover.
class MobileFrameBudget {
    double seconds{}, gpuSum{};
    unsigned frames{}, samples{}, pressure{}, headroom{};
    double cooldown{};
    unsigned grassLevel{};
public:
    // Only the legacy cards use a variable draw distance.
    float grassRange(bool software = true) const
    {
        return software ? 60.f : 8.f - 2.5f * float(grassLevel);
    }

    float update(double dt, double gpuMs, bool hot, float scale, float ceiling, bool grass = false)
    {
        if (!(dt > 0 && dt < 1)) {
            const auto level = grassLevel;
            *this = {};
            grassLevel = grass ? level : 0;
            return scale;
        }
        seconds += dt;
        ++frames;
        if (gpuMs > 0 && std::isfinite(gpuMs)) {
            gpuSum += gpuMs;
            ++samples;
        }
        // 120 exact 1/60 s samples can sum to just under two in binary.
        if (seconds < 2. - 1.e-9) return scale;
        const double fps = frames / seconds;
        const double gpu = samples ? gpuSum / samples : 0;
        cooldown = std::max(0., cooldown - std::max(seconds, 2.));
        seconds = gpuSum = 0;
        frames = samples = 0;
        // The GPU governor can stretch work into the 13–15 ms range even
        // at a steady 60 Hz. Reserve 1 ms of the frame for pacing jitter.
        constexpr double budgetMs = 1000. / 60.;
        pressure = (hot || gpu > budgetMs - 1. || fps < 59.4) ? pressure + 1 : 0;
        headroom = (!hot && gpu > 0 && gpu < 12. && fps >= 59.8) ? headroom + 1 : 0;
        if (grass && pressure && grassLevel < 2) {
            ++grassLevel;
            // Severe stalls must still trigger the regular resolution fallback.
            if (!hot && fps >= 56 && gpu < 18.) pressure = 0;
        }
        if (grass && grassLevel && scale >= ceiling && cooldown <= 0 && headroom >= 15) {
            --grassLevel;
            headroom = 0;
            return scale;
        }
        if (cooldown > 0 || (pressure < 2 && headroom < 15)) return scale;
        const float next = std::clamp((std::round(scale * 200.f) + (pressure ? -10.f : 10.f)) / 200.f,
                                      std::min(.65f, ceiling), ceiling);
        pressure = headroom = 0;
        if (std::abs(next - scale) < .001f) return scale;
        cooldown = 12;
        // SceneResources truncates scaled extents. Avoid losing a row
        // when a nominal integer such as 720 * .65 rounds just below it.
        return std::min(ceiling, std::nextafter(next, 1.f));
    }
};
}
