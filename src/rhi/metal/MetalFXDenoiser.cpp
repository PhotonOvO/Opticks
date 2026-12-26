#include "MetalDevice.h"
#include "MetalCommandBuffer.h"
#include "MetalCommon.h"
#include <cstring>
#include <stdexcept>

namespace demo::rhi::metal {
namespace {
class MetalFXDenoiser final : public Device::TemporalDenoiser {
  MTL4FX::TemporalDenoisedScaler* scaler;
public:
  explicit MetalFXDenoiser(MTL4FX::TemporalDenoisedScaler* value) : scaler(value) {}
  ~MetalFXDenoiser() override { scaler->release(); }

  void encode(CommandBuffer& commands, const Device::DenoiseInputs& in) override {
    auto& cmd = static_cast<MetalCommandBuffer&>(commands);
    auto* native = const_cast<MTL4::CommandBuffer*>(cmd.nativeHandle());
    if (!native) throw std::runtime_error("MetalFX requires an active command buffer");
    auto texture = [&](TextureHandle handle, MTL::TextureUsage usage) {
      const auto* record = cmd.resources().tryGetTexture(handle);
      if (!record || !record->nativeTexture || (record->nativeTexture->usage() & usage) != usage)
        throw std::runtime_error("Missing or incompatible MetalFX denoiser texture");
      cmd.trackTexture(handle);
      return record->nativeTexture;
    };
    scaler->setColorTexture(texture(in.color, scaler->colorTextureUsage()));
    scaler->setDepthTexture(texture(in.depth, scaler->depthTextureUsage()));
    scaler->setMotionTexture(texture(in.motion, scaler->motionTextureUsage()));
    scaler->setNormalTexture(texture(in.normal, scaler->normalTextureUsage()));
    scaler->setRoughnessTexture(texture(in.roughness, scaler->roughnessTextureUsage()));
    scaler->setDiffuseAlbedoTexture(texture(in.diffuse, scaler->diffuseAlbedoTextureUsage()));
    scaler->setSpecularAlbedoTexture(texture(in.specular, scaler->specularAlbedoTextureUsage()));
    scaler->setSpecularHitDistanceTexture(texture(in.specularDistance, scaler->specularHitDistanceTextureUsage()));
    scaler->setOutputTexture(texture(in.output, scaler->outputTextureUsage()));
    simd::float4x4 view, projection;
    std::memcpy(&view, in.view, sizeof(view));
    std::memcpy(&projection, in.projection, sizeof(projection));
    scaler->setWorldToViewMatrix(view);
    scaler->setViewToClipMatrix(projection);
    scaler->setShouldResetHistory(in.reset);
    scaler->setJitterOffsetX(in.jitterX);
    scaler->setJitterOffsetY(in.jitterY);
    // MetalFX encodes its own passes outside the RHI encoder state tracker.
    auto* barrier = native->computeCommandEncoder();
    if (!barrier) throw std::runtime_error("Cannot synchronize MetalFX inputs");
    barrier->barrierAfterStages(MTL::StageAll, MTL::StageAll, MTL4::VisibilityOptionDevice);
    barrier->endEncoding();
    scaler->encodeToCommandBuffer(native);
    cmd.barrier(StageFlags::all, StageFlags::all, HazardFlags::textureWrites);
  }
};
}

std::unique_ptr<Device::TemporalDenoiser> MetalDevice::createTemporalDenoiser(
    Extent2D size, Extent2D output, TextureFormat depth) {
  using Descriptor = MTLFX::TemporalDenoisedScalerDescriptor;
  if (!m_compiler || !Descriptor::supportsMetal4FX(m_device)) return {};
  auto desc = NS::TransferPtr(Descriptor::alloc()->init());
  desc->setInputWidth(size.width);
  desc->setInputHeight(size.height);
  desc->setOutputWidth(output.width);
  desc->setOutputHeight(output.height);
  desc->setColorTextureFormat(MTL::PixelFormatRGBA16Float);
  desc->setDepthTextureFormat(toMetalPixelFormat(depth));
  desc->setMotionTextureFormat(MTL::PixelFormatRGBA16Float);
  desc->setNormalTextureFormat(MTL::PixelFormatRGBA16Float);
  desc->setDiffuseAlbedoTextureFormat(MTL::PixelFormatRGBA16Float);
  desc->setSpecularAlbedoTextureFormat(MTL::PixelFormatRGBA16Float);
  desc->setRoughnessTextureFormat(MTL::PixelFormatR32Float);
  desc->setSpecularHitDistanceTextureEnabled(true);
  desc->setSpecularHitDistanceTextureFormat(MTL::PixelFormatR32Float);
  desc->setOutputTextureFormat(MTL::PixelFormatRGBA16Float);
  auto* scaler = desc->newTemporalDenoisedScaler(m_device, m_compiler);
  if (!scaler) return {};
  scaler->setDepthReversed(true);
  scaler->setPreExposure(1.f);
  // The ray guide uses previous-minus-current UV, including moving reflections.
  scaler->setMotionVectorScaleX(float(size.width));
  scaler->setMotionVectorScaleY(float(size.height));
  scaler->setJitterOffsetX(0.f);
  scaler->setJitterOffsetY(0.f);
  return std::make_unique<MetalFXDenoiser>(scaler);
}
}
