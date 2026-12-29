#include "MetalFXFrameGeneration.h"
#include "MetalPresentTrace.h"
#include "MetalPairReadback.h"
#include <limits>
#include <stdexcept>

#include "MetalCommon.h"

#include <Foundation/Foundation.hpp>
#include <sys/event.h>
#include <mach/mach_time.h>
#include <algorithm>
#include <cstdio>
#include <chrono>

namespace demo::rhi::metal
{
namespace
{
// Scoped autorelease pool for the worker threads. Without it, autoreleased Metal
// objects accumulate for the whole thread lifetime and are released during thread
// exit TLS cleanup, which over-releases objects already torn down at shutdown.
struct AutoreleaseScope
{
  NS::AutoreleasePool* pool{NS::AutoreleasePool::alloc()->init()};
  ~AutoreleaseScope() { pool->release(); }
};
} // namespace
namespace
{
// Fullscreen copy shader used to blit back buffers / interpolated frames into a
// drawable. Kept inline so the present thread does not depend on the embedded
// shader catalog.
constexpr const char* kCopyShaderSource = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct CopyOut { float4 position [[position]]; float2 uv; };
vertex CopyOut copyVertex(uint vid [[vertex_id]]) {
  CopyOut o;
  o.uv = float2((vid << 1) & 2, vid & 2);
  o.position = float4(o.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
  return o;
}
fragment float4 copyFragment(CopyOut in [[stage_in]], texture2d<float> tex [[texture(0)]]) {
  constexpr sampler s(filter::linear);
  return tex.sample(s, in.uv);
}
kernel void copyBlendKernel(texture2d<float, access::read> src [[texture(0)]],
                            texture2d<float, access::read> overlay [[texture(1)]],
                            texture2d<float, access::write> dst [[texture(2)]],
                            uint2 gid [[thread_position_in_grid]]) {
  float4 base = src.read(gid);
  float4 u = overlay.read(gid);
  float3 rgb = base.rgb * (1.0 - u.a) + u.rgb * u.a;
  dst.write(float4(rgb, base.a), gid);
}
)MSL";
} // namespace

MetalFXFrameGeneration::~MetalFXFrameGeneration()
{
  shutdown();
}

bool MetalFXFrameGeneration::init(MTL::Device* device, MTL4::Compiler* compiler,
                                  CA::MetalLayer* layer, float minPresentDuration)
{
  shutdown();
  if(device == nullptr || compiler == nullptr || layer == nullptr)
    return false;
  if(!MTLFX::FrameInterpolatorDescriptor::supportsMetal4FX(device))
    return false;

  m_device = device;
  m_device->retain();
  m_compiler = compiler; // borrowed; owned by MetalDevice
  m_layer = layer;
  m_layer->retain();
  m_minDuration = minPresentDuration;

  NS::Error* error = nullptr;
  auto* queueDesc = MTL4::CommandQueueDescriptor::alloc()->init();
  queueDesc->setLabel(nsString("MetalFX present queue"));
  m_presentQueue = m_device->newMTL4CommandQueue(queueDesc, &error);
  queueDesc->release();
  if(m_presentQueue == nullptr)
    return false;
  for(auto& slot : m_slots)
  {
    slot.allocator = m_device->newCommandAllocator();
    if(!slot.allocator) return false;
  }
  m_consumed = m_device->newSharedEvent();
  if(!m_consumed) return false;
  m_frameEvent = m_device->newSharedEvent();
  m_paceEvent = m_device->newSharedEvent();
  m_paceEvent2 = m_device->newSharedEvent();
  m_timerQueue = kqueue();
  if(!m_frameEvent || !m_paceEvent || !m_paceEvent2 || m_timerQueue < 0) return false;

  auto* library = m_device->newLibrary(nsString(kCopyShaderSource), nullptr, &error);
  if(library == nullptr)
    return false;
  m_copyLibrary = library;
  auto* vertexFn = library->newFunction(nsString("copyVertex"));
  auto* fragmentFn = library->newFunction(nsString("copyFragment"));
  auto* pipelineDesc = MTL::RenderPipelineDescriptor::alloc()->init();
  pipelineDesc->setVertexFunction(vertexFn);
  pipelineDesc->setFragmentFunction(fragmentFn);
  pipelineDesc->colorAttachments()->object(0)->setPixelFormat(MTL::PixelFormatBGRA8Unorm);
  m_copyPipeline = m_device->newRenderPipelineState(pipelineDesc, &error);
  pipelineDesc->release();
  // UI overlay blend pipeline: same fullscreen triangle, but alpha-blends the
  // (RGBA8) ImGui overlay onto the (BGRA8) drawable instead of an opaque copy.
  auto* blendFn = library->newFunction(nsString("copyBlendKernel"));
  m_uiBlendPipeline = m_device->newComputePipelineState(blendFn, &error);
  blendFn->release();
  vertexFn->release();
  fragmentFn->release();
  if(m_copyPipeline == nullptr)
    return false;
  {
    auto* argDesc = MTL4::ArgumentTableDescriptor::alloc()->init();
    argDesc->setMaxTextureBindCount(3);
    m_uiBlendArgTable = m_device->newArgumentTable(argDesc, nullptr);
    argDesc->release();
  }

  m_layer->setMaximumDrawableCount(3);
  m_supported = true;
  // shutdown() leaves m_numQueued=-1 to stop prior threads; reset the scheduling
  // state before launching the new present/pacing threads.
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    m_numQueued = 0;
    m_framesInFlight = 0;
    m_paceCount = 0;
    m_presentsPending = false;
    m_bufferIndex = 0;
    m_frameEventValue = 0;
  }
  m_presentThread = std::thread(&MetalFXFrameGeneration::presentThreadFunction, this);
  m_pacingThread = std::thread(&MetalFXFrameGeneration::pacingThreadFunction, this);
  return true;
}

void MetalFXFrameGeneration::shutdown()
{
  if(m_presentThread.joinable()) drainPendingPresents();
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    m_numQueued = -1;
    m_threadCV.notify_one();
    m_pacingCV.notify_one();
  }
  if(m_presentThread.joinable()) m_presentThread.join();
  if(m_pacingThread.joinable()) m_pacingThread.join();

  releaseTargets();
  if(m_interpolator != nullptr) { m_interpolator->release(); m_interpolator = nullptr; }
  if(m_copyPipeline != nullptr) { m_copyPipeline->release(); m_copyPipeline = nullptr; }
  if(m_uiBlendPipeline != nullptr) { m_uiBlendPipeline->release(); m_uiBlendPipeline = nullptr; }
  if(m_uiBlendArgTable != nullptr) { m_uiBlendArgTable->release(); m_uiBlendArgTable = nullptr; }
  if(m_copyLibrary != nullptr) { m_copyLibrary->release(); m_copyLibrary = nullptr; }
  if(m_fgResidencySet != nullptr) { m_fgResidencySet->release(); m_fgResidencySet = nullptr; }
  if(m_frameEvent != nullptr) { m_frameEvent->release(); m_frameEvent = nullptr; }
  if(m_paceEvent != nullptr) { m_paceEvent->release(); m_paceEvent = nullptr; }
  if(m_paceEvent2 != nullptr) { m_paceEvent2->release(); m_paceEvent2 = nullptr; }
  if(m_consumed != nullptr) { m_consumed->release(); m_consumed = nullptr; }
  for(auto& slot : m_slots)
  {
    if(slot.allocator) slot.allocator->release();
    slot = {};
  }
  if(m_presentQueue != nullptr) { m_presentQueue->release(); m_presentQueue = nullptr; }
  if(m_timerQueue >= 0) { close(m_timerQueue); m_timerQueue = -1; }
  if(m_layer != nullptr) { m_layer->release(); m_layer = nullptr; }
  m_compiler = nullptr;
  if(m_device != nullptr) { m_device->release(); m_device = nullptr; }
  m_supported = false;
  m_width = m_height = 0;
  m_bufferIndex = 0;
  m_frameEventValue = 0;
  m_framesInFlight = 0;
  m_paceCount = 0;
  m_presentsPending = false;
}

void MetalFXFrameGeneration::releaseTargets()
{
  for(uint32_t i = 0; i < kNumBuffers; ++i)
  {
    if(m_backBuffers[i] != nullptr) { m_backBuffers[i]->release(); m_backBuffers[i] = nullptr; }
    if(m_interpolationOutputs[i] != nullptr) { m_interpolationOutputs[i]->release(); m_interpolationOutputs[i] = nullptr; }
    if(m_uiOverlays[i] != nullptr) { m_uiOverlays[i]->release(); m_uiOverlays[i] = nullptr; }
  }
}

void MetalFXFrameGeneration::ensureInterpolator(uint32_t inputWidth, uint32_t inputHeight,
                                                MTL::PixelFormat depthFormat)
{
  if(!m_supported || m_device == nullptr || m_compiler == nullptr ||
     m_width == 0 || m_height == 0 || inputWidth == 0 || inputHeight == 0)
    return;
  if(depthFormat == MTL::PixelFormatInvalid)
    depthFormat = MTL::PixelFormatDepth32Float;
  if(m_interpolator != nullptr && m_inputWidth == inputWidth && m_inputHeight == inputHeight
     && m_depthFormat == depthFormat)
    return;
  if(m_interpolator != nullptr)
  {
    drainPendingPresents();
    m_interpolator->release();
    m_interpolator = nullptr;
  }
  auto* desc = MTLFX::FrameInterpolatorDescriptor::alloc()->init();
  desc->setInputWidth(inputWidth);
  desc->setInputHeight(inputHeight);
  desc->setOutputWidth(m_width);
  desc->setOutputHeight(m_height);
  desc->setColorTextureFormat(MTL::PixelFormatBGRA8Unorm);
  desc->setOutputTextureFormat(MTL::PixelFormatBGRA8Unorm);
  desc->setDepthTextureFormat(depthFormat);
  desc->setMotionTextureFormat(MTL::PixelFormatRG16Float);
  m_interpolator = desc->newFrameInterpolator(m_device, m_compiler);
  desc->release();
  m_inputWidth = inputWidth;
  m_inputHeight = inputHeight;
  m_depthFormat = depthFormat;
}

void MetalFXFrameGeneration::resize(uint32_t width, uint32_t height)
{
  if(!m_supported || width == 0 || height == 0)
    return;
  if(width == m_width && height == m_height && m_backBuffers[0] != nullptr)
    return;
  drainPendingPresents();
  releaseTargets();
  if(m_interpolator != nullptr) { m_interpolator->release(); m_interpolator = nullptr; }
  m_inputWidth = 0;
  m_inputHeight = 0;
  m_width = width;
  m_height = height;
  ensureInterpolator(width, height);

  // Both convenience descriptors are autoreleased. Releasing them here
  // can free an unrelated, subsequently reused object when the pool drains.
  auto* texDesc = MTL::TextureDescriptor::texture2DDescriptor(
    MTL::PixelFormatBGRA8Unorm, width, height, false);
  texDesc->setStorageMode(MTL::StorageModePrivate);
  for(uint32_t i = 0; i < kNumBuffers; ++i)
  {
    texDesc->setUsage(MTL::TextureUsageShaderRead | MTL::TextureUsageShaderWrite |
                      MTL::TextureUsageRenderTarget);
    m_backBuffers[i] = m_device->newTexture(texDesc);
    texDesc->setUsage(MTL::TextureUsageShaderRead | MTL::TextureUsageRenderTarget);
    m_interpolationOutputs[i] = m_device->newTexture(texDesc);
  }

  // Screen-space UI overlay matching the swapchain pixel format so ImGui's
  // swapchain pipeline binds cleanly under Metal API validation. Alpha-blended
  // onto each drawable by the present thread's copyBlendKernel.
  const MTL::PixelFormat uiFormat =
    (m_layer != nullptr && m_layer->pixelFormat() != MTL::PixelFormatInvalid)
      ? m_layer->pixelFormat()
      : MTL::PixelFormatBGRA8Unorm;
  auto* uiDesc = MTL::TextureDescriptor::texture2DDescriptor(
    uiFormat, width, height, false);
  uiDesc->setStorageMode(MTL::StorageModePrivate);
  uiDesc->setUsage(MTL::TextureUsageShaderRead | MTL::TextureUsageRenderTarget);
  for(uint32_t i = 0; i < kNumBuffers; ++i)
    m_uiOverlays[i] = m_device->newTexture(uiDesc);

  if(m_fgResidencySet != nullptr) { m_fgResidencySet->release(); m_fgResidencySet = nullptr; }
  auto* rsDesc = MTL::ResidencySetDescriptor::alloc()->init();
  m_fgResidencySet = m_device->newResidencySet(rsDesc, nullptr);
  rsDesc->release();
  if(m_fgResidencySet != nullptr)
  {
    for(uint32_t i = 0; i < kNumBuffers; ++i)
    {
      m_fgResidencySet->addAllocation(m_backBuffers[i]);
      m_fgResidencySet->addAllocation(m_interpolationOutputs[i]);
      if(m_uiOverlays[i] != nullptr) m_fgResidencySet->addAllocation(m_uiOverlays[i]);
    }
    // MTL4::ArgumentTable is an NS::Referencing object, not an MTL::Allocation;
    // adding it here made the driver treat the table as an allocation and
    // faulted in -[AGXResidencySet _commitAddedAllocations:...]. Argument
    // tables are made resident through the encoder, not the residency set.
    m_fgResidencySet->commit();
  }
  m_width = width;
  m_height = height;
}

MTL::Texture* MetalFXFrameGeneration::backBuffer() const noexcept
{
  return m_backBuffers[m_bufferIndex];
}

MTL::Texture* MetalFXFrameGeneration::uiOverlay() const noexcept
{
  return m_uiOverlays[m_bufferIndex];
}

MTL::Texture* MetalFXFrameGeneration::uiOverlayAt(uint32_t index) const noexcept
{
  return index < kNumBuffers ? m_uiOverlays[index] : nullptr;
}

uint32_t MetalFXFrameGeneration::currentBufferIndex() const noexcept
{
  return m_bufferIndex;
}

void MetalFXFrameGeneration::encodeBackBufferCopy(MTL4::CommandBuffer* commandBuffer,
                                                  MTL::Texture* source)
{
  if(commandBuffer == nullptr || source == nullptr)
    return;
  auto& slot = m_slots[m_bufferIndex];
  if(slot.signal)
  {
    if(!m_consumed->waitUntilSignaledValue(slot.signal, std::numeric_limits<uint64_t>::max()))
      throw std::runtime_error("MetalFX presenter slot wait failed");
    slot.allocator->reset();
  }
  slot.interpolated = false;
  MTL::Texture* dest = m_backBuffers[m_bufferIndex];
  if(dest == nullptr)
    return;
  if(m_fgResidencySet != nullptr)
    commandBuffer->useResidencySet(m_fgResidencySet);
  auto* encoder = commandBuffer->computeCommandEncoder();
  encoder->barrierAfterQueueStages(MTL::StageAll, MTL::StageBlit,
                                   MTL4::VisibilityOptionDevice);
  encoder->copyFromTexture(source, dest);
  encoder->barrierAfterStages(MTL::StageBlit, MTL::StageAll,
                              MTL4::VisibilityOptionDevice);
  encoder->endEncoding();
}

void MetalFXFrameGeneration::encodeInterpolation(
  MTL4::CommandBuffer* commandBuffer, MTL::Texture* depth, MTL::Texture* motion,
  float motionScaleX, float motionScaleY, float jitterX, float jitterY,
  float fovRadians, float nearZ, float farZ, float aspect, bool reset)
{
  if(commandBuffer == nullptr)
    return;
  const uint32_t inW = (motion != nullptr)
    ? static_cast<uint32_t>(motion->width())
    : ((depth != nullptr) ? static_cast<uint32_t>(depth->width()) : m_width);
  const uint32_t inH = (motion != nullptr)
    ? static_cast<uint32_t>(motion->height())
    : ((depth != nullptr) ? static_cast<uint32_t>(depth->height()) : m_height);
  const MTL::PixelFormat depthFmt = (depth != nullptr)
    ? depth->pixelFormat()
    : MTL::PixelFormatDepth32Float;
  reset |= !m_interpolator || inW != m_inputWidth || inH != m_inputHeight || depthFmt != m_depthFormat;
  ensureInterpolator(inW, inH, depthFmt);
  if(!m_interpolator) return;
  if(m_fgResidencySet != nullptr)
    commandBuffer->useResidencySet(m_fgResidencySet);
  const uint32_t current = m_bufferIndex;
  const uint32_t previous = (m_bufferIndex + kNumBuffers - 1) % kNumBuffers;
  m_interpolator->setColorTexture(m_backBuffers[current]);
  // Even on a cut, encode the new frame so the next previous color
  // actually matches the last encode. Skipping it leaves stale motion
  // history in MetalFX and extrapolates across the cut.
  m_interpolator->setShouldResetHistory(reset);
  m_interpolator->setPrevColorTexture(m_backBuffers[reset ? current : previous]);
  m_interpolator->setDepthTexture(depth);
  m_interpolator->setMotionTexture(motion);
  m_interpolator->setOutputTexture(m_interpolationOutputs[current]);
  m_interpolator->setDepthReversed(true);
  m_interpolator->setMotionVectorScaleX(motionScaleX);
  m_interpolator->setMotionVectorScaleY(motionScaleY);
  m_interpolator->setJitterOffsetX(jitterX);
  m_interpolator->setJitterOffsetY(jitterY);
  // MTLFXFrameInterpolator.fieldOfView is vertical FOV in degrees.
  m_interpolator->setFieldOfView(fovRadians * 57.29577951308232f);
  m_interpolator->setNearPlane(nearZ);
  m_interpolator->setFarPlane(farZ);
  m_interpolator->setAspectRatio(aspect);
  m_interpolator->encodeToCommandBuffer(commandBuffer);
  m_slots[current].interpolated = !reset;
}

void MetalFXFrameGeneration::present(uint64_t frame, MetalPresentTrace* trace, bool overlayWritten)
{
  if(!m_supported)
    return;
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    auto& slot = m_slots[m_bufferIndex];
    slot.frame = frame;
    slot.trace = trace;
    slot.overlayWritten = overlayWritten;
    slot.signal = m_frameEventValue;
    m_framesInFlight++;
    m_numQueued++;
    m_paceCount++;
    m_presentsPending = true;
    m_threadCV.notify_one();
    m_pacingCV.notify_one();
    while(m_framesInFlight >= 2 || m_numQueued >= 2)
      m_scheduleCV.wait(lock);
    m_bufferIndex = (m_bufferIndex + 1) % kNumBuffers;
  }
}

void MetalFXFrameGeneration::drainPendingPresents()
{
  std::unique_lock<std::mutex> lock(m_mutex);
  while(m_presentsPending)
    m_scheduleCV.wait(lock);
  lock.unlock();
  // The worker may have queued a wait for the pacing event. Keep the
  // pacing thread alive, and the textures resident, until that wait retires.
  if(m_frameEventValue && m_consumed)
    m_consumed->waitUntilSignaledValue(m_frameEventValue, std::numeric_limits<uint64_t>::max());
}

void MetalFXFrameGeneration::copyTexture(MTL4::CommandBuffer* commandBuffer,
                                         MTL::Texture* dest, MTL::Texture* src)
{
  // Metal 4 binds via argument tables, so use a compute texture copy instead of a
  // render blit (formats/sizes match: BGRA8Unorm display-resolution).
  auto* encoder = commandBuffer->computeCommandEncoder();
  encoder->copyFromTexture(src, dest);
  encoder->endEncoding();
}

void MetalFXFrameGeneration::copyBlend(MTL4::CommandBuffer* commandBuffer,
                                       MTL::Texture* drawable, MTL::Texture* src, MTL::Texture* overlay)
{
  if(commandBuffer == nullptr || drawable == nullptr || src == nullptr)
    return;
  if(m_uiBlendPipeline == nullptr || m_uiBlendArgTable == nullptr || overlay == nullptr)
  {
    copyTexture(commandBuffer, drawable, src);
    return;
  }
  m_uiBlendArgTable->setTexture(src->gpuResourceID(), 0);
  m_uiBlendArgTable->setTexture(overlay->gpuResourceID(), 1);
  m_uiBlendArgTable->setTexture(drawable->gpuResourceID(), 2);
  auto* encoder = commandBuffer->computeCommandEncoder();
  encoder->setComputePipelineState(m_uiBlendPipeline);
  encoder->setArgumentTable(m_uiBlendArgTable);
  encoder->dispatchThreads(MTL::Size(m_width, m_height, 1), MTL::Size(16, 16, 1));
  encoder->endEncoding();
}

void MetalFXFrameGeneration::presentThreadFunction()
{
  MetalPairReadback readback;
  uint32_t bufferIndex = 0;

  for(;;)
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    if(m_numQueued == 0)
    {
      m_presentsPending = false;
      m_scheduleCV.notify_one();
    }
    while(m_numQueued == 0)
      m_threadCV.wait(lock);
    if(m_numQueued < 0)
      break;
    const PresentSlot slot = m_slots[bufferIndex];
    lock.unlock();

    // Drain autoreleased Metal objects each iteration (not at thread exit).
    AutoreleaseScope poolScope;

    // UI is optional. Without a UI pass this slot can contain uninitialized
    // data or content left by a previous use.
    auto* overlay = slot.overlayWritten ? m_uiOverlays[bufferIndex] : nullptr;
    const bool capture = slot.trace && readback.enabled();
    // Wait once even if the first drawable is unavailable. A missing
    // drawable must not shift the render or pacing events for later pairs.
    m_presentQueue->wait(m_frameEvent, slot.signal);
    // Present the interpolated frame first.
    {
      CA::MetalDrawable* drawable = m_layer->nextDrawable();
      {
        std::unique_lock<std::mutex> l(m_mutex);
        m_numQueued--;
        m_scheduleCV.notify_one();
      }
      if(drawable != nullptr)
      {
        m_presentQueue->wait(reinterpret_cast<MTL::Drawable*>(drawable));
        auto* cb = m_device->newCommandBuffer();
        cb->beginCommandBuffer(slot.allocator);
        if(m_fgResidencySet != nullptr) cb->useResidencySet(m_fgResidencySet);
        if(m_layer->residencySet() != nullptr) cb->useResidencySet(m_layer->residencySet());
        // On reset both presentations must use the exact current color.
        auto* first = slot.interpolated ? m_interpolationOutputs[bufferIndex] : m_backBuffers[bufferIndex];
        copyBlend(cb, drawable->texture(), first, overlay);
        if(capture) readback.encode(m_device, cb, drawable->texture(), false);
        cb->endCommandBuffer();
        m_presentQueue->commit(&cb, 1);
        m_presentQueue->wait(m_paceEvent, 2 * slot.signal - 1);
        m_presentQueue->signalDrawable(reinterpret_cast<MTL::Drawable*>(drawable));
        if(slot.trace)
          slot.trace->observe(reinterpret_cast<MTL::Drawable*>(drawable), slot.frame,
                              slot.interpolated ? MetalPresentTrace::Kind::interpolated
                                                : MetalPresentTrace::Kind::duplicate);
        drawable->present();
        // nextDrawable() returns an autoreleased drawable; the per-iteration
        // AutoreleaseScope releases it. Do not release it manually (double release).
        cb->release();
      }
    }

    // Then present the real rendered frame.
    {
      CA::MetalDrawable* drawable = m_layer->nextDrawable();
      if(drawable != nullptr)
      {
        m_presentQueue->wait(reinterpret_cast<MTL::Drawable*>(drawable));
        auto* cb = m_device->newCommandBuffer();
        cb->beginCommandBuffer(slot.allocator);
        if(m_fgResidencySet != nullptr) cb->useResidencySet(m_fgResidencySet);
        if(m_layer->residencySet() != nullptr) cb->useResidencySet(m_layer->residencySet());
        copyBlend(cb, drawable->texture(), m_backBuffers[bufferIndex], overlay);
        if(capture) readback.encode(m_device, cb, drawable->texture(), true);
        cb->endCommandBuffer();
        m_presentQueue->commit(&cb, 1);
        m_presentQueue->wait(m_paceEvent2, 2 * slot.signal);
        m_presentQueue->signalDrawable(reinterpret_cast<MTL::Drawable*>(drawable));
        if(slot.trace)
          slot.trace->observe(reinterpret_cast<MTL::Drawable*>(drawable), slot.frame,
                              MetalPresentTrace::Kind::rendered);
        drawable->present();
        // Autoreleased drawable; released by the AutoreleaseScope (see above).
        cb->release();
      }
    }

    m_presentQueue->signalEvent(m_consumed, slot.signal);
    if(capture) readback.save(slot.frame, m_consumed, slot.signal);
    {
      std::unique_lock<std::mutex> l(m_mutex);
      m_framesInFlight--;
      m_scheduleCV.notify_one();
    }
    bufferIndex = (bufferIndex + 1) % kNumBuffers;
  }
}

void MetalFXFrameGeneration::pacingThreadFunction()
{
  mach_timebase_info_data_t info;
  mach_timebase_info(&info);
  const uint64_t maxDeltaNs = 100000000;
  const uint64_t maxDelta = maxDeltaNs * info.denom / info.numer;
  const uint64_t minHalf = static_cast<uint64_t>(m_minDuration * 1e9 * info.denom / info.numer);
  uint64_t time = 0;
  uint64_t frame = 0;
  uint64_t paceEventValue = 0;

  for(;;)
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    // Also wake on the shutdown flag (m_numQueued < 0), otherwise a zero paceCount
    // would keep waiting forever and the join in shutdown() would hang.
    while(m_paceCount == 0 && m_numQueued >= 0)
      m_pacingCV.wait(lock);
    if(m_numQueued < 0)
      break;
    m_paceCount--;
    lock.unlock();

    AutoreleaseScope poolScope;
    // CPU submission can lead the GPU by several frames. Starting a timer
    // at submit would let both gates expire before the images are ready.
    if(!m_frameEvent->waitUntilSignaledValue(++frame, std::numeric_limits<uint64_t>::max()))
      std::fprintf(stderr, "[MetalFX] frame pacing wait failed\n");
    const uint64_t prevTime = time;
    time = mach_absolute_time();
    m_paceEvent->setSignaledValue(++paceEventValue);
    const uint64_t delta = prevTime ? std::min(time - prevTime, maxDelta) : 0;
    const uint64_t timeStamp = time + std::max(minHalf, (delta * 31) >> 6);

    struct kevent64_s timerEvent, eventOut;
    struct timespec timeout = {0, static_cast<long>(maxDeltaNs)};
    EV_SET64(&timerEvent, 0, EVFILT_TIMER, EV_ADD | EV_ONESHOT | EV_ENABLE,
             NOTE_CRITICAL | NOTE_LEEWAY | NOTE_MACHTIME | NOTE_ABSOLUTE,
             timeStamp, 0, 0, 0);
    kevent64(m_timerQueue, &timerEvent, 1, &eventOut, 1, 0, &timeout);
    m_paceEvent2->setSignaledValue(++paceEventValue);
  }
}
} // namespace demo::rhi::metal