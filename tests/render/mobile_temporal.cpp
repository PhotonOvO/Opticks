#include "../../src/render/renderer/MobileTemporal.h"

// Mirror the five-tap FS kernel. A nonpositive total breaks normalization
// and can completely suppress the current color during reprojection.
static float tap(float x, float y, float kernel)
{
    const float t = std::min(1.f, (x*x + y*y) * kernel * kernel * .25f) - 1.f;
    return (.75f*t + t*t) * t*t;
}

int main()
{
    using namespace demo::mobile;
    const auto native = temporalScale(1280, 720, 1280, 720);
    if (native.kernel != 1.f || native.box != 1.f) return 1;
    const auto scaled = temporalScale(1024, 576, 1280, 720);
    if (scaled.kernel != 1.25f || std::abs(scaled.box - 3.8146973f) > .0001f) return 2;
    const auto small = temporalScale(320, 180, 1280, 720);
    if (small.box != 20.f) return 3;
    for (unsigned percent = 65; percent <= 100; ++percent)
    {
        const auto s = temporalScale(1280 * percent / 100, 720 * percent / 100, 1280, 720);
        for (int i = 0; i <= 32; ++i)
            for (int j = 0; j <= 32; ++j)
            {
                const float x = i / 64.f, y = j / 64.f;
                const float sum = tap(x,y,s.kernel) + tap(x-1,y,s.kernel) + tap(x+1,y,s.kernel)
                                + tap(x,y-1,s.kernel) + tap(x,y+1,s.kernel);
                if (!(sum > .08f)) return 9;
            }
    }
    const float blend = meterBlend(1.f / 60.f, true);
    if (std::abs((1.f - blend) * (1.f - blend) - (1.f - meterBlend(1.f / 30.f, true))) > 1e-5f) return 4;
    if (meterBlend(1.f / 60.f, false) != 1.f || meterBlend(2.f, true) != 1.f) return 5;
    int current[2] = {1, 2}, previous[2] = {};
    beginPose(current, previous, false);
    if (previous[1] != 2) return 6;
    current[1] = 9;
    beginPose(current, previous, true);
    if (previous[1] != 2) return 7;
    commitPose(current, previous);
    if (previous[1] != 9) return 8;
    return 0;
}
