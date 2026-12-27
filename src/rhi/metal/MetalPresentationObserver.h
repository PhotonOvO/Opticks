#pragma once

namespace demo::rhi::metal
{
// Optional, scoped to the thread submitting an onscreen benchmark frame.
// Return true only when the observer has scheduled presentation itself.
using PresentObserver = bool (*)(void* drawable);
// Only the opt-in diagnostic run synchronously reads these two textures.
inline thread_local bool capturePresentation = false;
inline thread_local void* capturedUpscale = nullptr;
inline thread_local PresentObserver presentObserver = nullptr;
// Optional pre-presentation metering on the same queue as the drawable copy.
using CompositionObserver = void (*)(void* commandBuffer, void* texture);
inline thread_local CompositionObserver compositionObserver = nullptr;
}
