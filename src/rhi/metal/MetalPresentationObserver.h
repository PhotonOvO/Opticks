#pragma once

namespace demo::rhi::metal
{
// Optional, scoped to the thread submitting an onscreen benchmark frame.
// Return true only when the observer has scheduled presentation itself.
using PresentObserver = bool (*)(void* drawable);
inline thread_local PresentObserver presentObserver = nullptr;
}
