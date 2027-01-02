#pragma once

#ifdef MGIP_FRAME_TRACE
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
