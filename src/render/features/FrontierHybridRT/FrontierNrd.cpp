#include "FrontierNrd.h"
#include "../../../rhi/RHICommandBuffer.h"
#include <cstring>
#include <stdexcept>

#ifdef DEMO_METAL_NRD
#include "_autogen/FrontierNrd.metallib.h"
#include <algorithm>
#else
#define NOMINMAX
#include <windows.h>
#include <filesystem>
#endif
namespace demo::frontier {
namespace {
#ifdef DEMO_METAL_NRD
struct Runtime {
#define FRONTIER_API(name) decltype(&nrd::name) name = &nrd::name
#else
// Resolve the library next to this executable or Blender DLL. No PATH search and
// no load-time dependency on NRD for raster or reference tracing.
class Runtime {
  static HMODULE open() {
    HMODULE owner{};
    wchar_t path[32768]{};
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCWSTR>(&open),&owner))
      throw std::runtime_error("Cannot locate Frontier module");
    auto n=GetModuleFileNameW(owner,path,32768);
    if(!n || n>=32768) throw std::runtime_error("Cannot locate Frontier deployment");
    const auto dll=std::filesystem::path(path).parent_path()/L"NRD.dll";
    auto h=LoadLibraryExW(dll.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!h) throw std::runtime_error("Frontier HybridRT requires NRD.dll 4.18.0 beside the renderer");
    return h;
  }
  struct Module { HMODULE value=open(); ~Module(){FreeLibrary(value);} } module;
  template<typename T> T resolve(const char* name) {
    auto function=GetProcAddress(module.value,name);
    if(!function) throw std::runtime_error("Incompatible NRD 4.18.0 API");
    return reinterpret_cast<T>(function);
  }
public:
#define FRONTIER_API(name) decltype(&nrd::name) name=resolve<decltype(&nrd::name)>(#name)
#endif
  FRONTIER_API(GetLibraryDesc);
  FRONTIER_API(CreateInstance);
  FRONTIER_API(GetInstanceDesc);
  FRONTIER_API(SetCommonSettings);
  FRONTIER_API(GetComputeDispatches);
  FRONTIER_API(DestroyInstance);
#undef FRONTIER_API
};
Runtime& api(){static Runtime runtime;return runtime;}
}

using namespace rhi;
using Type = nrd::ResourceType;
using State = ResourceState;
namespace {
void check(nrd::Result result, const char *operation) {
  if (result != nrd::Result::SUCCESS)
    throw std::runtime_error(operation);
}
TextureFormat formatFor(nrd::Format f) {
  using F = nrd::Format;
  using T = TextureFormat;
  switch (f) {
  case F::R16_SFLOAT:
    return T::r16Sfloat;
  case F::R32_SFLOAT:
    return T::r32Sfloat;
  case F::RGBA16_SFLOAT:
    return T::rgba16Sfloat;
  // Widen internal channels without changing shader integer or float classes.
  case F::R16_UINT:
  case F::R32_UINT:
    return T::r32Uint;
  case F::R8_UNORM:
  case F::RG8_UNORM:
  case F::RGBA8_UNORM:
    return T::rgba8Unorm;
  case F::R10_G10_B10_A2_UNORM:
    return T::rgba16Sfloat;
  default:
    throw std::runtime_error("Unsupported REBLUR pool texture format");
  }
}
} // namespace

FrontierNrd::FrontierNrd(Device &device) : d(device) {
  const auto *lib = api().GetLibraryDesc();
  if (!lib || lib->versionMajor != 4 || lib->versionMinor != 18 ||
      lib->versionBuild != 0 || unsigned(lib->normalEncoding) != 2 ||
      unsigned(lib->roughnessEncoding) != 1)
    throw std::runtime_error("Expected NRD 4.18.0 normal=2 roughness=1");
  const nrd::DenoiserDesc denoiser{id, nrd::Denoiser::REBLUR_DIFFUSE_SPECULAR};
  check(api().CreateInstance({{}, &denoiser, 1}, instance),
        "NRD CreateInstance failed");
}

void FrontierNrd::initialize(uint16_t w, uint16_t h) {
  if (!w || !h || width)
    throw std::invalid_argument(
        "Invalid NRD extent or duplicate initialization");
  width = w;
  height = h;
  const auto &desc = *api().GetInstanceDesc(*instance);
  if (desc.resourcesSpaceIndex != 0 ||
      desc.constantBufferAndSamplersSpaceIndex != 1 ||
      desc.resourcesBaseRegisterIndex || desc.constantBufferRegisterIndex ||
      desc.samplersBaseRegisterIndex || desc.samplersNum != 2)
    throw std::runtime_error("Incompatible NRD register layout");
  for (unsigned i = 0; i < 2; ++i) {
    const bool linear = desc.samplers[i] == nrd::Sampler::LINEAR_CLAMP;
    const auto filter = linear ? Filter::linear : Filter::nearest;
    samplers[i] = d.createSampler(
        {filter, filter, linear ? MipmapMode::linear : MipmapMode::nearest,
         AddressMode::clampToEdge, AddressMode::clampToEdge,
         AddressMode::clampToEdge});
  }
  auto allocate = [&](auto &pool, const nrd::TextureDesc *data,
                      uint32_t count) {
    pool.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
      const auto s = data[i].downsampleFactor;
      if (!s)
        throw std::runtime_error("Invalid NRD pool scale");
      auto &target = pool[i];
      const auto format = formatFor(data[i].format);
      target.image = d.createTexture(
          {.format = format,
           .usage = TextureUsageFlags::sampled | TextureUsageFlags::storage,
           .extent = {(uint32_t(w) + s - 1) / s, (uint32_t(h) + s - 1) / s, 1},
           .debugName = "Frontier.REBLUR"});
      target.view = d.createTextureView({target.image, format});
    }
  };
  allocate(permanent, desc.permanentPool, desc.permanentPoolSize);
  allocate(transient, desc.transientPool, desc.transientPoolSize);
  pipelines.resize(desc.pipelinesNum);
  for(auto& slot:slots) slot.dispatches.resize(desc.descriptorPoolDesc.setsMaxNum);
}

FrontierNrd::Pipeline &FrontierNrd::pipeline(uint32_t index) {
  auto &p = pipelines.at(index);
  if (!p.handle.isNull())
    return p;
  const auto &desc = *api().GetInstanceDesc(*instance);
  const auto &spec = desc.pipelines[index];
#ifdef DEMO_METAL_NRD
  const auto kernel = std::find_if(std::begin(nrdKernels), std::end(nrdKernels),
      [&](const auto& entry) { return entry.name == spec.shaderIdentifier; });
  if (kernel == std::end(nrdKernels))
    throw std::runtime_error("Missing Metal REBLUR permutation");
  // MSC uses separate descriptor tables for t, u, s and b registers.
  unsigned counts[tableCount] = {0, 0, 2, 1};
  for (unsigned i = 0; i < spec.resourceRangesNum; ++i) {
    const auto &range = spec.resourceRanges[i];
    counts[range.descriptorType == nrd::DescriptorType::TEXTURE ? 0 : 1] += range.descriptorsNum;
  }
  constexpr ArgumentType types[] = {ArgumentType::sampledTexture, ArgumentType::storageTexture,
                                    ArgumentType::sampler, ArgumentType::uniformBuffer};
  for (unsigned i = 0; i < tableCount; ++i) {
    std::vector<ArgumentBinding> bindings;
    for (unsigned j = 0; j < std::max(1u, counts[i]); ++j)
      bindings.push_back({j, types[i], ShaderStage::compute});
    p.layouts[i] = d.createArgumentLayout({.bindings = bindings});
  }
  p.library = d.createShaderLibrary({.format = ShaderIRFormat::metalLibrary,
      .data = kernel->data, .debugName = spec.shaderIdentifier});
  const PipelineBindingSchemaStorage schema{p.layouts};
  p.handle = d.createComputePipeline({
      .shaderStage = {.stage = ShaderStage::compute, .library = p.library, .entryPoint = "main"},
      .bindingSchema = schema.view(), .threadgroupSize = kernel->group,
      .bindingABI = ComputeBindingABI::mscRootSignature});
#else
  const auto &blob = spec.computeShaderDXIL;
  if (!blob.bytecode || !blob.size)
    throw std::runtime_error("NRD is missing embedded DXIL");
  std::vector<ArgumentBinding> bindings;
  for (unsigned i = 0; i < spec.resourceRangesNum; ++i) {
    const auto &range = spec.resourceRanges[i];
    const auto type = range.descriptorType == nrd::DescriptorType::TEXTURE
                          ? ArgumentType::sampledTexture
                          : ArgumentType::storageTexture;
    for (unsigned j = 0; j < range.descriptorsNum; ++j)
      bindings.push_back(
          {uint32_t(bindings.size()), type, ShaderStage::compute});
  }
  p.layouts[0] = d.createArgumentLayout({.bindings = bindings});
  bindings = {{0, ArgumentType::sampler, ShaderStage::compute},
              {1, ArgumentType::sampler, ShaderStage::compute}};
  if (spec.hasConstantData)
    bindings.push_back({2, ArgumentType::uniformBuffer, ShaderStage::compute});
  p.layouts[1] = d.createArgumentLayout({.bindings = bindings});
  p.library = d.createShaderLibrary(
      {.format = ShaderIRFormat::dxil,
       .data = {static_cast<const std::byte *>(blob.bytecode),
                size_t(blob.size)},
       .debugName = spec.shaderIdentifier});
  const PipelineBindingSchemaStorage schema{p.layouts};
  p.handle = d.createComputePipeline(
      {.shaderStage = {.stage = ShaderStage::compute,
                       .library = p.library,
                       .entryPoint = desc.shaderEntryPoint},
       .bindingSchema = schema.view()});
#endif
  return p;
}

void FrontierNrd::prepare(nrd::CommonSettings settings, Inputs &inputs, unsigned slot) {
  if(slot>=3) throw std::runtime_error("Invalid NRD frame slot");
  auto& dispatches=slots[slot].dispatches;
  const auto last=slots[slot].last;
  if (!width || pending || (last.isValid() && !queue->isComplete(last)))
    throw std::runtime_error("NRD frame still pending or not initialized");
  if (settings.resourceSize[0] != width || settings.resourceSize[1] != height ||
      !settings.rectSize[0] || !settings.rectSize[1] ||
      settings.rectSize[0] > width || settings.rectSize[1] > height)
    throw std::invalid_argument("Invalid NRD render rectangle");
  if (reset)
    settings.accumulationMode = nrd::AccumulationMode::CLEAR_AND_RESTART;
  reset = true;
  check(api().SetCommonSettings(*instance, settings),
        "NRD SetCommonSettings failed");
  const nrd::DispatchDesc *list = nullptr;
  check(api().GetComputeDispatches(*instance, &id, 1, list, count),
        "NRD GetComputeDispatches failed");
  if (!list || !count)
    throw std::runtime_error("Empty NRD dispatch list");
  if (count > dispatches.size())
    dispatches.resize(count);
  proposed.clear();
  for (uint32_t i = 0; i < count; ++i) {
    const auto &src = list[i];
    auto &item = dispatches[i];
    auto &p = pipeline(src.pipelineIndex);
    if (item.pipeline != &p) {
      for (unsigned j = 0; j < tableCount; ++j) {
        if (!item.tables[j].isNull())
          d.destroyArgumentTable(item.tables[j]);
        item.tables[j] = {};
        item.tables[j] = d.createArgumentTable({.layout = p.layouts[j]});
      }
      item.pipeline = &p;
    }
    item.x = src.gridWidth;
    item.y = src.gridHeight;
    item.barriers.clear();
    auto &writes = item.writes;
    writes.clear();
    for (unsigned j = 0; j < src.resourcesNum; ++j) {
      const auto &r = src.resources[j];
      auto &texture =
          r.type == Type::PERMANENT_POOL   ? permanent.at(r.indexInPool)
          : r.type == Type::TRANSIENT_POOL ? transient.at(r.indexInPool)
                                           : inputs.at(r.type);
      if (texture.image.isNull() || texture.view.isNull())
        throw std::runtime_error("Missing NRD input");
      const bool read = r.descriptorType == nrd::DescriptorType::TEXTURE;
      const auto next = read ? State::ShaderRead : State::ShaderWrite;
      auto &old = proposed.try_emplace(&texture, texture.state).first->second;
      if (old != next || !read)
        item.barriers.push_back({texture.image, old, next});
      old = next;
      writes.push_back({.binding = j,
                        .type = read ? ArgumentType::sampledTexture
                                     : ArgumentType::storageTexture,
                        .textureView = texture.view,
                        .accessIntent = read
                                            ? ArgumentAccessIntent::sampledRead
                                            : ArgumentAccessIntent::readWrite});
    }
#ifdef DEMO_METAL_NRD
    const auto split = std::stable_partition(writes.begin(), writes.end(), [](const auto& w) {
      return w.type == ArgumentType::sampledTexture;
    });
    unsigned index = 0;
    for (auto it = split; it != writes.end(); ++it)
      it->binding = index++;
    index = 0;
    for (auto it = writes.begin(); it != split; ++it)
      it->binding = index++;
    if (split != writes.begin())
      d.updateArgumentTable(item.tables[0], std::span{writes.begin(), split});
    if (split != writes.end())
      d.updateArgumentTable(item.tables[1], std::span{split, writes.end()});
#else
    d.updateArgumentTable(item.tables[0], writes);
#endif
    writes.clear();
    for (unsigned j = 0; j < 2; ++j)
      writes.push_back({.binding = j,
                        .type = ArgumentType::sampler,
                        .sampler = samplers[j]});
#ifdef DEMO_METAL_NRD
    d.updateArgumentTable(item.tables[2], writes);
    writes.clear();
#endif
    const auto &desc = *api().GetInstanceDesc(*instance);
    if (desc.pipelines[src.pipelineIndex].hasConstantData) {
      if (!src.constantBufferData || !src.constantBufferDataSize ||
          src.constantBufferDataSize > desc.constantBufferMaxDataSize)
        throw std::runtime_error("Invalid NRD constants");
      const auto bytes = (desc.constantBufferMaxDataSize + 255u) & ~255u;
      if (item.constants.isNull())
        item.constants = d.createBuffer({.size = bytes,
                                         .usage = BufferUsageFlags::uniform,
                                         .memoryUsage = MemoryUsage::cpuToGpu,
                                         .allowArgumentTableBinding = true});
      void *dst = d.mapBuffer(item.constants);
      if (!dst)
        throw std::runtime_error("Cannot map NRD constants");
      std::memcpy(dst, src.constantBufferData, src.constantBufferDataSize);
      d.unmapBuffer(item.constants);
      writes.push_back({.binding = uint32_t(writes.size()),
                        .type = ArgumentType::uniformBuffer,
                        .buffer = item.constants,
                        .size = bytes});
    }
    if (!writes.empty())
      d.updateArgumentTable(item.tables[tableCount - 1], writes);
  }
  currentSlot=slot;
  pending = true;
}

void FrontierNrd::record(CommandBuffer &cmd) {
  auto& dispatches=slots[currentSlot].dispatches;
  if (!pending || recorded)
    throw std::logic_error("NRD dispatch list is not ready");
  for (unsigned i = 0; i < count; ++i) {
    auto &item = dispatches[i];
    if (!item.barriers.empty())
      cmd.resourceBarrier(item.barriers, {});
    auto *enc = cmd.beginComputePass();
    enc->setPipeline(item.pipeline->handle);
    for (unsigned j = 0; j < tableCount; ++j)
      enc->setArgumentTable(j, item.tables[j]);
    enc->dispatch({item.x, item.y, 1});
    cmd.endEncoding();
  }
  recorded = true;
}

void FrontierNrd::finish(Queue &q, SubmissionToken submitted) {
  if (!pending || (!recorded && submitted.isValid()))
    throw std::logic_error("Unexpected NRD completion");
  if (submitted.isValid()) {
    for (auto [resource, state] : proposed)
      resource->state = state;
    slots[currentSlot].last=token=submitted;
    queue = &q;
    reset = false;
  }
  pending = false;
  recorded = false;
}

FrontierNrd::~FrontierNrd() {
  if (token.isValid() && !queue->isComplete(token))
    queue->wait(token);
  for(auto& slot:slots) for (auto &item : slot.dispatches) {
    for (auto table : item.tables)
      if (!table.isNull())
        d.destroyArgumentTable(table);
    if (!item.constants.isNull())
      d.destroyBuffer(item.constants);
  }
  for (auto &p : pipelines) {
    if (!p.handle.isNull())
      d.destroyPipeline(p.handle);
    if (!p.library.isNull())
      d.destroyShaderLibrary(p.library);
    for (auto layout : p.layouts)
      if (!layout.isNull())
        d.destroyArgumentLayout(layout);
  }
  for (auto sampler : samplers)
    if (!sampler.isNull())
      d.destroySampler(sampler);
  for (auto *pool : {&permanent, &transient})
    for (auto &t : *pool) {
      if (!t.view.isNull())
        d.destroyTextureView(t.view);
      if (!t.image.isNull())
        d.destroyTexture(t.image);
    }
  api().DestroyInstance(*instance);
}
} // namespace demo::frontier
