#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace test_util {

inline int failures = 0;

inline void check(bool condition,
                  const char* expression,
                  const char* file,
                  int line) {
    if (!condition) {
        std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", file, line,
                     expression);
        ++failures;
    }
}

inline void check_u64(std::uint64_t actual,
                      std::uint64_t expected,
                      const char* expression,
                      const char* file,
                      int line) {
    if (actual != expected) {
        std::fprintf(stderr,
                     "%s:%d: CHECK_EQ failed: %s (actual=%llu expected=%llu)\n",
                     file,
                     line,
                     expression,
                     static_cast<unsigned long long>(actual),
                     static_cast<unsigned long long>(expected));
        ++failures;
    }
}

inline std::vector<std::uint8_t> bytes(const std::string& text) {
    return std::vector<std::uint8_t>(text.begin(), text.end());
}

inline std::string text(const std::vector<std::uint8_t>& data) {
    return std::string(data.begin(), data.end());
}

inline int finish(const char* suite) {
    if (failures == 0) {
        std::printf("%s: all checks passed\n", suite);
        return 0;
    }
    std::fprintf(stderr, "%s: %d check(s) failed\n", suite, failures);
    return 1;
}

}  // namespace test_util

#define CHECK(expr) \
    ::test_util::check((expr), #expr, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected) \
    ::test_util::check_u64(static_cast<std::uint64_t>(actual), \
                           static_cast<std::uint64_t>(expected), \
                           #actual " == " #expected, \
                           __FILE__, \
                           __LINE__)

#define CHECK_STR(actual, expected) \
    ::test_util::check((actual) == (expected), \
                       #actual " == " #expected, \
                       __FILE__, \
                       __LINE__)
