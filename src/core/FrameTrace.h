#pragma once

#ifdef MGIP_FRAME_TRACE
#include "MobileSubmitTiming.h"
#include <cerrno>
#include <cstdio>
#include <string>
#include <time.h>
#include <unistd.h>

namespace frame_trace
{
// The NativeActivity render thread owns the stream for the process lifetime.
// A surface recreation must not truncate an in-progress capture.
inline std::FILE* trace = nullptr;
inline double lastGpuMs = 0;
inline bool measureLightingReplay = false;
inline bool clockBounds = false;
// The playback app has one swapchain and submits on its render thread.
inline int submitPhaseUs = 0;
inline bool sparePresentImage = false;
#ifdef MGIP_OPAQUE_MATERIAL_ORDER
inline unsigned materialOrder = 1;
#endif
inline uint32_t nextPresentId = 0;
inline MobileSubmitTiming submitTiming;

inline int64_t monotonicNs() noexcept
{
    timespec stamp{};
    if (clock_gettime(CLOCK_MONOTONIC, &stamp) != 0) return 0;
    return int64_t(stamp.tv_sec) * 1'000'000'000 + stamp.tv_nsec;
}

// Single NativeActivity render thread. Collect first, write after present so no
// trace I/O falls inside the measured acquire, submit or present calls.
struct CpuTimeline
{
    enum Point { Begin, Acquire, Acquired, Ready, Submit, Submitted, Present, Presented, Count };
    struct Stamp { long long wall, cpu; };
    Stamp stamps[Count]{};
    uint32_t presentId = 0;

    void mark(Point point) noexcept
    {
        timespec cpu{};
        const auto ns = clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu) == 0
            ? int64_t(cpu.tv_sec) * 1'000'000'000 + cpu.tv_nsec : 0;
        stamps[point] = {monotonicNs(), ns};
    }

    void write(unsigned long long frame) const noexcept
    {
        if (!trace) return;
        std::fprintf(trace, "cpu_wsi %llu %u", frame, presentId);
        for (const auto& s : stamps) std::fprintf(trace, " %lld %lld", s.wall, s.cpu);
        std::fputc('\n', trace);
    }
};
inline bool measureCpuTimeline = false;
inline CpuTimeline cpuTimeline;

inline void paceSubmission(unsigned long long frame) noexcept
{
    const auto before = monotonicNs();
    const auto target = submitTiming.deadline(nextPresentId, before, submitPhaseUs);
    if (target)
    {
        const timespec until{time_t(target / 1'000'000'000), long(target % 1'000'000'000)};
        if (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, nullptr) == EINTR)
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, nullptr);
    }
    if (trace)
        std::fprintf(trace, "submit_phase %llu %u %d %lld %lld %lld\n", frame, nextPresentId,
                     submitPhaseUs, (long long)before, (long long)target, (long long)monotonicNs());
}

// Same clock as sample_qprofiler. These are outer CPU bounds, not GPU timestamps.
inline unsigned long long bootNs() noexcept
{
    timespec stamp{};
    if (clock_gettime(CLOCK_BOOTTIME, &stamp) != 0) return 0;
    return static_cast<unsigned long long>(stamp.tv_sec) * 1'000'000'000ull + stamp.tv_nsec;
}
// Zero keeps the original low-overhead fragment-only diagnostic.
inline unsigned statisticsPeriod = 0;

inline bool openTrace(const char* directory)
{
    if (trace) return true;
    if (!directory) return false;
    const auto path = std::string(directory) + "/frame-" + std::to_string(getpid()) + ".log";
    trace = std::fopen(path.c_str(), "w");
    return trace != nullptr;
}
} // namespace frame_trace
#endif
