#pragma once

#ifdef MGIP_FRAME_TRACE
#include <cstdio>
#include <string>
#include <unistd.h>

namespace frame_trace
{
// The NativeActivity render thread owns the stream for the process lifetime.
// A surface recreation must not truncate an in-progress capture.
inline std::FILE* trace = nullptr;
inline double lastGpuMs = 0;
inline bool measureLightingReplay = false;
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
