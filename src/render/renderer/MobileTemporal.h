#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace demo::mobile {
struct TemporalScale { float kernel, box; };

// The five-tap FS kernel needs a positive weight sum even halfway between
// four input pixels. Above 1.25 its normalization loses headroom and at
// sqrt(2) the three nearest weights there reach zero. Keep the true box scale.
inline TemporalScale temporalScale(unsigned width, unsigned height, unsigned outWidth, unsigned outHeight)
{
    const float x = float(outWidth) / std::max(width, 1u);
    const float area = x * float(outHeight) / std::max(height, 1u);
    return {std::min(1.25f, x), std::min(20.f, area * area * area)};
}

inline float meterBlend(float dt, bool valid)
{
    if (!valid || !(dt > 0 && dt < .25f)) return 1.f;
    return -std::expm1(-dt / .35f);
}

template<class T, std::size_t N>
void commitPose(const T (&current)[N], T (&previous)[N])
{
    std::copy_n(current, N, previous);
}

template<class T, std::size_t N>
void beginPose(const T (&current)[N], T (&previous)[N], bool valid)
{
    if (!valid) commitPose(current, previous);
}
}
