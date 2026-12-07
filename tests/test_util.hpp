#pragma once

#include <cstdio>

namespace testutil {

inline int& failures() {
  static int count = 0;
  return count;
}

inline int summary(const char* name) {
  if (failures() == 0) {
    std::printf("[PASS] %s\n", name);
    return 0;
  }
  std::printf("[FAIL] %s: %d check(s) failed\n", name, failures());
  return 1;
}

} // namespace testutil

#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::printf("  check failed at %s:%d: %s\n", __FILE__, __LINE__,     \
                  #cond);                                                  \
      ++testutil::failures();                                              \
    }                                                                      \
  } while (0)
