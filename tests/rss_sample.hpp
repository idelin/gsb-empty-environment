#pragma once

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>

#if defined(__APPLE__)
#include <mach/mach.h>
#endif

namespace gsb::test_util {

// Resident set size in bytes of the current process, or 0 when unavailable.
inline std::uint64_t current_rss_bytes() {
#if defined(__APPLE__)
  mach_task_basic_info_data_t info{};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  kern_return_t status = task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                                  reinterpret_cast<task_info_t>(&info), &count);
  if (status != KERN_SUCCESS) return 0;
  return static_cast<std::uint64_t>(info.resident_size);
#elif defined(__linux__)
  std::ifstream status_file("/proc/self/status");
  std::string line;
  while (std::getline(status_file, line)) {
    if (line.rfind("VmRSS:", 0) == 0) {
      const char* pointer = line.c_str() + 6;
      while (*pointer == ' ' || *pointer == '\t') ++pointer;
      std::uint64_t kilobytes = 0;
      while (*pointer >= '0' && *pointer <= '9') {
        kilobytes = kilobytes * 10 + static_cast<std::uint64_t>(*pointer - '0');
        ++pointer;
      }
      return kilobytes * 1024ULL;
    }
  }
  return 0;
#else
  return 0;
#endif
}

inline bool under_sanitizer() {
#if defined(__has_feature)
  return __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) ||
         __has_feature(undefined_behavior_sanitizer);
#else
  return false;
#endif
}

}  // namespace gsb::test_util
