#include "../../src/core/MobileSubmitTiming.h"

int main()
{
    using frame_trace::MobileSubmitTiming;
    constexpr int64_t period = 16'666'667;
    constexpr int64_t start = 700'000'000'000'000;
    MobileSubmitTiming clock;
    const auto feed = [&](uint32_t id, int64_t stamp) {
        clock.observe(id, stamp);
    };
    const auto deadline = [&](int64_t now) { return clock.deadline(31, now, 8100); };
    if (deadline(start)) return 1;
    for (uint32_t i = 0; i < 4; ++i) feed(22 + i, start + i * period);
    if (deadline(start + 7 * period)) return 2;
    feed(26, start + 4 * period);
    constexpr auto goal = start + 6 * period + 8'100'000;
    if (deadline(goal - 2'000'000) != goal) return 3;
    if (clock.deadline(31, goal - 100'000, 0) || clock.deadline(31, goal - 100'000, 16667)) return 4;
    if (deadline(goal + 1) || deadline(goal - 20'000) || deadline(goal - 31'000'000)) return 5;
    if (deadline(goal - 20'000'000) != goal - 4'000'000) return 6;
    if (clock.deadline(26, start + 4 * period, 8100) || clock.deadline(42, start + 4 * period, 8100)) return 7;
    feed(24, start + 2 * period);
    if (deadline(goal - 100'000) != goal) return 8;
    feed(27, start + 6 * period); // A missed refresh invalidates the time prediction.
    if (deadline(goal - 100'000)) return 9;
    for (uint32_t i = 0; i < 6; ++i) feed(28 + i, start + 6 * period + (i + 1) * 8'333'333LL);
    if (clock.deadline(38, start + 11 * period, 8100)) return 10;
    for (uint32_t i = 0; i < 5; ++i) feed(34 + i, start + (i + 10) * period);
    if (clock.deadline(43, start + 16 * period, 8100) != start + 16 * period + 8'100'000) return 11;
    feed(40, start + 16 * period); // Missing feedback ID.
    if (clock.deadline(45, start + 18 * period, 8100)) return 12;
    clock = {};
    if (deadline(goal - 2'000'000)) return 13;
    return 0;
}
