#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

#include "gsb/auth/error.hpp"
#include "gsb/auth/bytes.hpp"

namespace gsb::test {

// Decode a hex string into a fixed-size array (for Nonce/ConfirmTag fields).
template <std::size_t N>
inline std::array<std::uint8_t, N> hexArray(const char* text) {
  const gsb::auth::Bytes bytes = gsb::auth::hexToBytes(text);
  std::array<std::uint8_t, N> out{};
  for (std::size_t i = 0; i < N && i < bytes.size(); ++i) {
    out[i] = bytes[i];
  }
  return out;
}

struct TestStats {
  int checks = 0;
  int failures = 0;
};

inline TestStats& stats() {
  static TestStats instance;
  return instance;
}

inline void check(bool condition, const char* expression, const char* file, int line,
                  const char* message = nullptr) {
  ++stats().checks;
  if (!condition) {
    ++stats().failures;
    std::printf("  FAIL %s:%d  CHECK(%s)", file, line, expression);
    if (message != nullptr) {
      std::printf("  [%s]", message);
    }
    std::printf("\n");
  }
}

inline int runSummary(const char* suite_name) {
  const TestStats& s = stats();
  std::printf("========================================\n");
  std::printf("[%s] checks=%d failures=%d\n", suite_name, s.checks, s.failures);
  return s.failures == 0 ? 0 : 1;
}

}  // namespace gsb::test

#define GSB_CHECK(cond) \
  ::gsb::test::check(static_cast<bool>(cond), #cond, __FILE__, __LINE__)

#define GSB_CHECK_MSG(cond, msg) \
  ::gsb::test::check(static_cast<bool>(cond), #cond, __FILE__, __LINE__, (msg))

#define GSB_CHECK_EQ(actual, expected)                                                       \
  do {                                                                                        \
    const auto& gsb_actual = (actual);                                                        \
    const auto& gsb_expected = (expected);                                                    \
    ::gsb::test::check(gsb_actual == gsb_expected, #actual " == " #expected, __FILE__,       \
                       __LINE__);                                                             \
  } while (0)

#define GSB_CHECK_ERROR(result, expected)                                                    \
  do {                                                                                        \
    auto gsb_result = (result);                                                               \
    if (gsb_result.ok()) {                                                                    \
      ::gsb::test::check(false, "result should be an error", __FILE__, __LINE__,              \
                         ::gsb::auth::authErrorString(expected).c_str());                    \
    } else {                                                                                  \
      ::gsb::test::check(gsb_result.error() == (expected), "error code", __FILE__, __LINE__, \
                         ::gsb::auth::authErrorString(gsb_result.error()).c_str());          \
    }                                                                                         \
  } while (0)

#define GSB_RUN(test_fn)                                                                      \
  do {                                                                                        \
    std::printf("[ RUN  ] %s\n", #test_fn);                                                   \
    test_fn();                                                                                \
    std::printf("[ PASS ] %s\n", #test_fn);                                                   \
  } while (0)
