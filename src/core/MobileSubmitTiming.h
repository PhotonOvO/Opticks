#pragma once

#include <cstdint>

namespace frame_trace
{
// Optional timing experiment for 60 Hz Android playback. All times use
// CLOCK_MONOTONIC, independent of the BOOTTIME samples used by QProfiler.
class MobileSubmitTiming
{
public:
    void observe(uint32_t id, uint64_t actualNs) noexcept
    {
        if (id <= m_last || !actualNs || actualNs > INT64_MAX) return;
        const int64_t interval = int64_t(actualNs) - m_anchorNs;
        if (id == m_last + 1 && interval >= 16'200'000 && interval <= 17'100'000)
        {
            if (m_stable < 4) ++m_stable;
        }
        else m_stable = 0;
        m_anchorNs = int64_t(actualNs);
        m_last = id;
    }

    // Estimate the display time of the next image from the most recent feedback.
    // Aim for the selected phase three refreshes before it reaches the screen.
    // Return zero to submit immediately on stale, late or unstable feedback.
    int64_t deadline(uint32_t nextId, int64_t now, int phaseUs) const noexcept
    {
        if (phaseUs <= 0 || phaseUs > 16'666 || nextId < 25 || nextId <= m_last ||
            nextId - m_last > 15 || m_stable < 4 || now < m_anchorNs ||
            m_anchorNs > INT64_MAX - 16 * periodNs)
            return 0;
        const int64_t frames = int64_t(nextId) - m_last - 3;
        const int64_t goal = m_anchorNs + frames * periodNs + phaseUs * 1000;
        if (goal <= now || goal - now <= 50'000 || goal - now > 30'000'000) return 0;
        return goal - now > 16'000'000 ? now + 16'000'000 : goal;
    }

private:
    static constexpr int64_t periodNs = 16'666'667;
    uint32_t m_last = 0;
    unsigned m_stable = 0;
    int64_t m_anchorNs = 0;
};
} // namespace frame_trace
