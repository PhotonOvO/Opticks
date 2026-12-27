#include "../../src/render/renderer/MobileFrameBudget.h"

int main()
{
    demo::MobileFrameBudget budget;
    float scale = .8f;
    auto run = [&](int seconds, double gpu, bool hot = false) {
        for (int i = 0; i < seconds * 60; ++i)
            scale = budget.update(1. / 60., gpu, hot, scale, .8f);
    };
    run(3, 20);
    if (scale != .8f) return 1;
    run(3, 20);
    if (std::abs(scale - .75f) > 1e-6f) return 2;
    run(8, 20);
    if (std::abs(scale - .75f) > 1e-6f) return 3;
    run(60, 8, true);
    if (int(scale * 720) != 468) return 4;
    run(20, 8);
    if (int(scale * 720) != 468) return 5;
    run(100, 8);
    if (scale != .8f) return 6;
    run(60, 12);
    if (scale != .8f) return 7;
    run(90, 14.9);
    if (scale != .8f) return 8;
    run(6, 16.2);
    if (std::abs(scale - .75f) > 1e-6f) return 9;
    run(35, 0);
    if (std::abs(scale - .75f) > 1e-6f) return 10;
    run(35, 11.2);
    if (scale != .8f) return 11;
    // CPU-bound missed presents still need a response with no GPU query.
    for (int i = 0; i < 6 * 55; ++i)
        scale = budget.update(1. / 55., 0., false, scale, .8f);
    if (std::abs(scale - .75f) > 1e-6f) return 12;
    budget = {};
    scale = .875f;
    for (int i = 0; i < 6 * 60; ++i)
        scale = budget.update(1. / 60., 16.5, false, scale, 1.f);
    if (int(scale * 1280) != 1056 || int(scale * 720) != 594) return 13;
    for (int i = 0; i < 35 * 60; ++i)
        scale = budget.update(1. / 60., 10., false, scale, 1.f);
    if (int(scale * 1280) != 1120 || int(scale * 720) != 630) return 14;
    budget = {};
    scale = 1.f;
    auto grass = [&](int windows, double gpu, bool hot = false) {
        for (int i = 0; i < windows * 120; ++i)
            scale = budget.update(1./60., gpu, hot, scale, 1.f, true);
    };
    grass(10, 14.9);
    if (scale != 1.f || budget.grassRange() != 60.f || budget.grassRange(false) != 8.f) return 15;
    grass(1, 16.);
    if (scale != 1.f || budget.grassRange() != 60.f || budget.grassRange(false) != 5.5f) return 16;
    grass(2, 16.);
    if (scale != 1.f || budget.grassRange() != 60.f || budget.grassRange(false) != 3.f) return 17;
    grass(1, 16.);
    if (int(scale*720) != 684) return 18;
    grass(15, 10.);
    if (scale != 1.f || budget.grassRange() != 60.f || budget.grassRange(false) != 3.f) return 19;
    grass(30, 10.);
    if (budget.grassRange() != 60.f || budget.grassRange(false) != 8.f) return 20;
    grass(2, 10., true);
    if (int(scale*720) != 684 || budget.grassRange() != 60.f || budget.grassRange(false) != 3.f) return 21;
    budget.update(2., 0., false, scale, 1.f, true);
    if (budget.grassRange() != 60.f || budget.grassRange(false) != 3.f) return 22;
    return 0;
}
