#pragma once

#include <cstdio>

#include "hvsec/report.h"

namespace testutil {

inline int& check_count() {
  static int count = 0;
  return count;
}

inline int& failure_count() {
  static int count = 0;
  return count;
}

inline bool has_code(const hvsec::Report& report, hvsec::Code code) {
  for (const hvsec::Finding& finding : report.findings()) {
    if (finding.code == code) {
      return true;
    }
  }
  return false;
}

}  // namespace testutil

#define CHECK(cond)                                                     \
  do {                                                                  \
    ++testutil::check_count();                                          \
    if (!(cond)) {                                                      \
      ++testutil::failure_count();                                      \
      std::printf("FAIL %s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
    }                                                                   \
  } while (0)

#define CHECK_HAS_CODE(report, code)                                       \
  do {                                                                     \
    ++testutil::check_count();                                             \
    if (!testutil::has_code((report), (code))) {                           \
      ++testutil::failure_count();                                         \
      std::printf("FAIL %s:%d: expected code %d in report\n", __FILE__,    \
                  __LINE__, static_cast<int>(code));                       \
    }                                                                      \
  } while (0)
