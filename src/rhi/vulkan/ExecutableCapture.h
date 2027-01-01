#pragma once
#if defined(__ANDROID__) && defined(MGIP_FRAME_TRACE)
#include "volk.h"
#include <algorithm>
#include <chrono>
#include <iomanip>
#include <stdexcept>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_map>
#include <vector>

#include "../../core/IsaRun.h"

namespace opticks_isa {
using Clock = std::chrono::steady_clock;
inline std::mutex lock;
inline std::ofstream index;
inline std::unordered_map<VkShaderModule, unsigned> modules;
inline std::unordered_map<VkPipeline, unsigned> pipelines;
inline std::set<std::pair<unsigned, std::string>> seen;
inline unsigned nextModule = 0, nextPipeline = 0;
inline PFN_vkGetPipelineExecutablePropertiesKHR getProps;
inline PFN_vkGetPipelineExecutableStatisticsKHR getStats;
inline PFN_vkGetPipelineExecutableInternalRepresentationsKHR getIR;

inline std::string clean(const char* s) {
  std::string text = s ? s : "";
  for (auto& c : text)
    if (c == '\t' || c == '\n' || c == '\r') c = ' ';
  return text;
}
inline void beginDevice(VkDevice device, VkPhysicalDevice physical,
                        bool supported) {
  if (!enabled) return;
  if (!index.is_open()) index.open(directory + "/index.tsv", std::ios::app);
  if (!index) {
    enabled = capture = false;
    __android_log_print(ANDROID_LOG_ERROR, "OpticksISA", "Cannot open capture index");
    return;
  }
  pipelines.clear();
  modules.clear();
  seen.clear();
  VkPhysicalDeviceDriverProperties drv{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
  VkPhysicalDeviceProperties2 prop{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &drv};
  vkGetPhysicalDeviceProperties(physical, &prop.properties);
  // Driver properties are core in Vulkan 1.2.
  if (prop.properties.apiVersion >= VK_API_VERSION_1_2)
    vkGetPhysicalDeviceProperties2(physical, &prop);
  getProps = reinterpret_cast<PFN_vkGetPipelineExecutablePropertiesKHR>(
      vkGetDeviceProcAddr(device, "vkGetPipelineExecutablePropertiesKHR"));
  getStats = reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(
      vkGetDeviceProcAddr(device, "vkGetPipelineExecutableStatisticsKHR"));
  getIR =
      reinterpret_cast<PFN_vkGetPipelineExecutableInternalRepresentationsKHR>(
          vkGetDeviceProcAddr(
              device, "vkGetPipelineExecutableInternalRepresentationsKHR"));
  capture = capture && supported && getProps && getStats && getIR;
  index << "device\t" << drv.driverID << '\t'
        << clean(prop.properties.deviceName) << '\t' << clean(drv.driverInfo)
        << '\t' << prop.properties.apiVersion << '\t' << capture << '\t'
        << feedback << std::endl;
  __android_log_print(ANDROID_LOG_INFO, "OpticksISA",
                      "driver=%d capture=%d feedback=%d", drv.driverID, capture,
                      feedback);
}
inline void save(const std::string& file, const void* data, size_t size) {
  std::ofstream f(directory + "/" + file, std::ios::binary);
  if (size) f.write(static_cast<const char*>(data), size);
  f.close();
  if (!f) index << "error\tfile\t" << file << std::endl;
}
inline void module(VkShaderModule shader, const void* bytes, size_t size,
                   const char* name) {
  if (!enabled) return;
  std::lock_guard guard(lock);
  const unsigned id = ++nextModule;
  modules[shader] = id;
  index << "module\t" << id << '\t' << size << '\t' << clean(name) << std::endl;
  if (capture) save("module-" + std::to_string(id) + ".spv", bytes, size);
}
inline void bind(VkPipeline pipeline) {
  if (!enabled || !capture) return;
  std::lock_guard guard(lock);
  const auto it = pipelines.find(pipeline);
  unsigned id = it == pipelines.end() ? 0 : it->second;
  if (seen.emplace(id, pass).second)
    index << "bind\t" << id << '\t' << clean(pass.c_str()) << std::endl;
}
template <class T, class F>
inline std::vector<T> enumerate(VkStructureType type, F fetch) {
  for (int attempt = 0; attempt < 5; ++attempt) {
    uint32_t count = 0;
    VkResult rc = fetch(&count, nullptr);
    if (rc == VK_INCOMPLETE) continue;
    if (rc != VK_SUCCESS)
      throw std::runtime_error("count=" + std::to_string(rc));
    if (!count) return {};
    std::vector<T> items(count);
    for (auto& item : items) item.sType = type;
    rc = fetch(&count, items.data());
    if (rc == VK_INCOMPLETE) continue;
    if (rc != VK_SUCCESS || count > items.size())
      throw std::runtime_error("fill=" + std::to_string(rc));
    items.resize(count);
    return items;
  }
  throw std::runtime_error("persistent VK_INCOMPLETE");
}
inline void representations(VkDevice device,
                            const VkPipelineExecutableInfoKHR& info,
                            const std::string& key) {
  using IR = VkPipelineExecutableInternalRepresentationKHR;
  auto query = [&](uint32_t* n, IR* dst) {
    return getIR(device, &info, n, dst);
  };
  for (int attempt = 0; attempt < 5; ++attempt) {
    auto items = enumerate<IR>(
        VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR,
        query);
    if (items.empty()) {
      index << "no-ir\t" << key << '\n';
      return;
    }
    std::vector<std::vector<char>> blobs(items.size());
    for (size_t j = 0; j < items.size(); ++j) {
      blobs[j].resize(std::max<size_t>(items[j].dataSize, 1));
      items[j].pData = blobs[j].data();
    }
    uint32_t count = uint32_t(items.size());
    VkResult rc = query(&count, items.data());
    if (rc == VK_INCOMPLETE || count != items.size()) continue;
    if (rc != VK_SUCCESS)
      throw std::runtime_error("IR payload=" + std::to_string(rc));
    for (size_t j = 0; j < count; ++j) {
      const auto& ir = items[j];
      if (ir.dataSize > blobs[j].size())
        throw std::runtime_error("IR truncated");
      std::string file =
          key + "-" + std::to_string(j) + (ir.isText ? ".txt" : ".bin");
      save(file, blobs[j].data(), ir.dataSize);
      index << "ir\t" << key << '\t' << j << '\t' << clean(ir.name) << '\t'
            << ir.isText << '\t' << ir.dataSize << '\t' << file << '\t'
            << clean(ir.description) << '\n';
    }
    return;
  }
  throw std::runtime_error("incomplete IR data");
}
inline void dump(VkDevice device, VkPipeline pipeline, unsigned id) {
  VkPipelineInfoKHR query{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, nullptr,
                          pipeline};
  auto results = enumerate<VkPipelineExecutablePropertiesKHR>(
      VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR,
      [&](uint32_t* count, VkPipelineExecutablePropertiesKHR* dst) {
        return getProps(device, &query, count, dst);
      });
  index << "count\t" << id << '\t' << results.size() << '\n';
  for (unsigned i = 0; i < results.size(); i++) {
    auto& e = results[i];
    std::string key = "p" + std::to_string(id) + "-e" + std::to_string(i);
    index << "exe\t" << key << '\t' << id << '\t' << i << '\t' << e.stages
          << '\t' << e.subgroupSize << '\t' << clean(e.name) << '\t'
          << clean(e.description) << '\n';
    VkPipelineExecutableInfoKHR info{
        VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, nullptr, pipeline, i};
    try {
      auto stats = enumerate<VkPipelineExecutableStatisticKHR>(
          VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR,
          [&](uint32_t* n, VkPipelineExecutableStatisticKHR* dst) {
            return getStats(device, &info, n, dst);
          });
      for (auto& s : stats) {
        index << "stat\t" << key << '\t' << clean(s.name) << '\t' << s.format
              << '\t';
        switch (s.format) {
          case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:
            index << s.value.b32;
            break;
          case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:
            index << s.value.i64;
            break;
          case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
            index << s.value.u64;
            break;
          case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR:
            index << std::setprecision(17) << s.value.f64;
            break;
          default:
            index << "unknown";
        }
        index << '\t' << clean(s.description) << '\n';
      }
    } catch (const std::exception& ex) {
      index << "error\t" << key << "\tstats\t" << ex.what() << '\n';
    }
    try {
      representations(device, info, key);
    } catch (const std::exception& ex) {
      index << "error\t" << key << "\tIR\t" << ex.what() << '\n';
    }
  }
}
inline std::string timing(const VkPipelineCreationFeedback& f) {
  return (f.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT)
             ? std::to_string(f.duration)
             : "NA";
}
struct Trace {
  VkPipelineCreationFeedback total{};
  std::vector<VkPipelineCreationFeedback> perStage;
  VkPipelineCreationFeedbackCreateInfo chain{
      VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO};
  Clock::time_point start;
  template <class T>
  void attach(T& create, uint32_t n) {
    if (!enabled) return;
    if (capture)
      create.flags |=
          VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR |
          VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
    perStage.resize(n);
    if (feedback) {
      chain.pNext = create.pNext;
      chain.pPipelineCreationFeedback = &total;
      chain.pipelineStageCreationFeedbackCount = n;
      chain.pPipelineStageCreationFeedbacks = perStage.data();
      create.pNext = &chain;
    }
    start = Clock::now();
  }
  void finish(VkResult result, VkDevice device, VkPipeline pipeline,
              const VkPipelineShaderStageCreateInfo* stages, unsigned variant,
              unsigned subpass) {
    if (!enabled) return;
    auto wall = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    Clock::now() - start)
                    .count();
    std::lock_guard guard(lock);
    unsigned id = ++nextPipeline;
    index << "pipe\t" << id << '\t'
          << (stages[0].stage == VK_SHADER_STAGE_COMPUTE_BIT ? "compute"
                                                             : "graphics")
          << '\t' << total.flags << '\t' << timing(total) << '\t' << wall
          << '\t' << variant << '\t' << subpass << '\t' << result << '\n';
    for (size_t j = 0; j < perStage.size(); ++j) {
      const auto& s = stages[j];
      const auto& f = perStage[j];
      index << "stage\t" << id << '\t' << j << '\t' << s.stage << '\t'
            << modules[s.module] << '\t' << clean(s.pName) << '\t' << f.flags
            << '\t' << timing(f) << '\t';
      if (auto* spec = s.pSpecializationInfo) {
        auto* bytes = static_cast<const unsigned char*>(spec->pData);
        for (uint32_t k = 0; k < spec->mapEntryCount; k++) {
          auto& m = spec->pMapEntries[k];
          index << m.constantID << '=';
          if (m.offset <= spec->dataSize && m.size <= spec->dataSize - m.offset)
            for (size_t u = 0; u < m.size; ++u)
              index << std::hex << std::setw(2) << std::setfill('0')
                    << unsigned(bytes[m.offset + u]) << std::dec;
          index << ';';
        }
      }
      index << '\n';
    }
    if (result == VK_SUCCESS && capture) {
      pipelines[pipeline] = id;
      try {
        dump(device, pipeline, id);
      } catch (const std::exception& e) {
        index << "error\t" << id << "\tproperties\t" << e.what() << '\n';
      }
    }
    index.flush();
  }
};
}  // namespace opticks_isa
#endif
