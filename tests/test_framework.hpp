#pragma once

#include <cstdio>
#include <stdexcept>
#include <string>

namespace scep_test {

struct TestFailure : std::runtime_error {
  explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

inline int& totalChecks() {
  static int value = 0;
  return value;
}

inline int& totalFailures() {
  static int value = 0;
  return value;
}

}  // namespace scep_test

#define SCEP_CHECK(condition)                                                         \
  do {                                                                                \
    ++scep_test::totalChecks();                                                       \
    if (!(condition)) {                                                               \
      throw scep_test::TestFailure(std::string("CHECK failed: ") + #condition +      \
                                    " at " + __FILE__ + ":" +                                         \
                                    std::to_string(__LINE__));                        \
    }                                                                                 \
  } while (0)

#define SCEP_CHECK_EQ(actual, expected)                                               \
  do {                                                                                \
    ++scep_test::totalChecks();                                                       \
    if (!((actual) == (expected))) {                                                  \
      throw scep_test::TestFailure(                                                  \
          std::string("CHECK_EQ failed: ") + #actual " == " #expected +               \
          " at " + __FILE__ + ":" + std::to_string(__LINE__));                        \
    }                                                                                 \
  } while (0)

#define SCEP_RUN(testFunction)                                                        \
  do {                                                                                \
    std::printf("[ RUN  ] %s\n", #testFunction);                                     \
    try {                                                                             \
      testFunction();                                                                \
      std::printf("[  OK  ] %s\n", #testFunction);                                   \
    } catch (const std::exception& error) {                                           \
      ++scep_test::totalFailures();                                                  \
      std::printf("[ FAIL ] %s: %s\n", #testFunction, error.what());                 \
    }                                                                                 \
  } while (0)
