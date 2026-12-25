#include "_autogen/MetalReadback.metallib.h"
#include "src/rhi/metal/MetalDevice.h"
#include "src/rhi/RHICommandAllocator.h"
#include "src/rhi/RHICommandBuffer.h"

#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace demo::rhi;

void check(bool ok, const std::string& message)
{
  if(!ok)
    throw std::runtime_error(message);
}

void run()
{
  metal::MetalDevice device;
  device.init({.enableValidationLayers = true, .enablePresentation = false});
  std::cout << "Metal 4 GPU: " << device.getDeviceName() << std::endl;
  auto* queue = device.getQueue(QueueClass::graphics);
  auto allocator = device.createCommandAllocator(QueueClass::graphics);
  auto command = allocator->createCommandBuffer();

  constexpr uint32_t width = 17, height = 9, pixels = width * height;
  constexpr uint32_t fillWords = 16385; // Cross the 64 KiB scratch chunk boundary.
  const auto upload = device.createBuffer(
    {pixels * 4, BufferUsageFlags::transferSrc, MemoryUsage::cpuToGpu});
  const auto output = device.createBuffer(
    {(2 * pixels + fillWords) * 4, BufferUsageFlags::transferDst, MemoryUsage::gpuToCpu});
  TextureDesc desc{};
  desc.format = TextureFormat::rgba8Unorm;
  desc.extent = {width, height, 1};
  desc.usage = TextureUsageFlags::transferSrc | TextureUsageFlags::transferDst |
               TextureUsageFlags::sampled | TextureUsageFlags::storage |
               TextureUsageFlags::colorAttachment;
  desc.mipLevels = 2;
  const auto source = device.createTexture(desc);
  const auto target = device.createTexture(desc);

  const auto library = device.createShaderLibrary({
    ShaderIRFormat::metalLibrary, std::as_bytes(std::span{readback_lib}), "Metal readback"});
  const ShaderEntry stages[] = {
    {ShaderStage::vertex, library, "readbackVertex"},
    {ShaderStage::fragment, library, "readbackFragment"}};
  const TextureFormat formats[] = {desc.format};
  const auto pipeline = device.createGraphicsPipeline({
    .shaderStages = stages, .renderingInfo = {.colorFormats = formats}});

  for(uint32_t frame = 0; frame < 3; ++frame)
  {
    const auto pixel = [frame](uint32_t x, uint32_t y) {
      return 0xff000000u | (frame << 16) | (y << 8) | x;
    };
    auto* input = static_cast<uint32_t*>(device.mapBuffer(upload));
    check(input != nullptr, "upload mapping failed");
    for(uint32_t i = 0; i < pixels; ++i)
      input[i] = pixel(i % width, i / width);
    device.unmapBuffer(upload);

    command->begin(*allocator);
    command->clearColorTexture(target, {}, {1, 0, 0, 1});
    command->barrier(StageFlags::rasterColorOut, StageFlags::rasterColorOut, HazardFlags::textureWrites);
    const RenderTargetDesc colors[] = {{.texture = target, .loadOp = LoadOp::load}};
    auto* render = command->beginRenderPass({.renderArea = {{0, 0}, {width, height}},
                                              .colorTargets = colors});
    render->setPipeline(pipeline);
    render->setViewport({0, 0, width, height});
    render->setScissor({{2, 1}, {5, 3}});
    render->draw({.vertexCount = 3});
    command->endEncoding();
    command->barrier(StageFlags::rasterColorOut, StageFlags::transfer, HazardFlags::textureWrites);
    auto* encoder = command->beginComputePass();
    BufferTextureCopyDesc copy{.buffer = upload, .texture = source, .width = width, .height = height};
    auto invalid = copy;
    invalid.mipLevel = 1;
    try
    {
      encoder->copyBufferToTexture(invalid);
      throw std::runtime_error("oversized mip upload accepted");
    }
    catch(const std::out_of_range&) {}
    encoder->copyBufferToTexture(copy);
    copy.texture = target;
    copy.buffer = output;
    invalid = copy;
    invalid.textureOffset.x = 1;
    try
    {
      encoder->copyTextureToBuffer(invalid);
      throw std::runtime_error("out-of-bounds readback accepted");
    }
    catch(const std::out_of_range&) {}
    encoder->copyTextureToBuffer(copy);
    const uint32_t pattern = 0x12345678u + frame;
    encoder->fillBuffer(output, 8 * pixels, 4 * fillWords, pattern);
    command->endEncoding();
    command->barrier(StageFlags::transfer, StageFlags::compute,
                     HazardFlags::textureWrites | HazardFlags::readBeforeWrite);
    encoder = command->beginComputePass();
    TextureBlitDesc flip{.srcTexture = source, .dstTexture = target};
    flip.srcOffsets[1] = {width, height, 1};
    flip.dstOffsets[0] = {width, 0, 0};
    flip.dstOffsets[1] = {0, height, 1};
    encoder->blitTexture(flip);
    command->endEncoding();
    command->barrier(StageFlags::compute, StageFlags::transfer, HazardFlags::textureWrites);
    encoder = command->beginComputePass();
    copy.bufferOffset = 4 * pixels;
    encoder->copyTextureToBuffer(copy);
    command->endEncoding();
    command->end();

    CommandBuffer* batch[] = {command.get()};
    const auto token = queue->submit({.commandBuffers = batch});
    check(token.isValid(), "invalid submission token");
    queue->wait(token);
    check(queue->isComplete(token), "wait returned before completion");
    const auto* data = static_cast<const uint32_t*>(device.mapBuffer(output));
    check(data != nullptr, "readback mapping failed");
    for(uint32_t i = 0; i < pixels; ++i)
    {
      const uint32_t x = i % width, y = i / width;
      const bool drawn = x >= 2 && x < 7 && y >= 1 && y < 4;
      check(data[i] == (drawn ? 0xff00ff00u : 0xff0000ffu),
            "draw/clear mismatch at pixel " + std::to_string(i));
      check(data[pixels + i] == pixel(width - 1 - i % width, i / width),
            "compute flip mismatch at pixel " + std::to_string(i));
    }
    for(uint32_t i = 0; i < fillWords; ++i)
      if(data[2 * pixels + i] != pattern)
        throw std::runtime_error("fill mismatch at word " + std::to_string(i));
    device.unmapBuffer(output);
    allocator->reset(token);
  }
  device.destroyPipeline(pipeline);
  device.destroyShaderLibrary(library);
  device.destroyTexture(target);
  device.destroyTexture(source);
  device.destroyBuffer(output);
  device.destroyBuffer(upload);
  device.collectGarbage();
}
} // namespace

int main()
{
  try { run(); }
  catch(const std::exception& error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
