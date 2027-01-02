#pragma once
#if defined(__ANDROID__) && defined(MGIP_FRAME_TRACE)
#include <android/log.h>
#include <stdlib.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace opticks_isa {
inline bool enabled = false, capture = false, feedback = false, taau = false;
inline std::string directory;
inline thread_local std::string pass;
inline void init(const char* root) {
  if (!root || enabled) return;
  std::string mode;
  std::ifstream(std::string(root) + "/isa-mode") >> mode;
  if (mode != "capture" && mode != "timing" && mode != "taau" &&
      mode != "taau-timing")
    return;
  capture = mode == "capture" || mode == "taau";
  taau = mode == "taau" || mode == "taau-timing";
  directory = std::string(root) + "/isa-" + std::to_string(getpid());
  std::error_code error;
  enabled = std::filesystem::create_directories(directory, error);
  // PID reuse must not disable pass timing or append to an old ISA dump.
  if (!enabled && !error) {
    auto unique = directory + "-XXXXXX";
    if (::mkdtemp(unique.data())) {
      directory = unique;
      enabled = true;
    }
  }
  __android_log_print(ANDROID_LOG_INFO, "OpticksISA",
                      "mode=%s dir=%s active=%d", mode.c_str(),
                      directory.c_str(), enabled);
}
}  // namespace opticks_isa
#endif
