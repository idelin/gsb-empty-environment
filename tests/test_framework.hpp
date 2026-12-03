#pragma once

#include <cstdio>
#include <exception>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace nas5g_test {

struct TestCase {
  std::string name;
  std::function<void()> function;
};

inline std::vector<TestCase>& testCases() {
  static std::vector<TestCase> cases;
  return cases;
}

struct Registrar {
  Registrar(const char* name, void (*function)()) {
    testCases().push_back(TestCase{name, [function]() { function(); }});
  }
};

class TestFailure : public std::runtime_error {
 public:
  explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

[[noreturn]] inline void failCheck(const std::string& expression,
                                    const char* file, int line,
                                    const std::string& extra) {
  std::string message = "check failed: " + expression + " at " + file + ":" +
                        std::to_string(line);
  if (!extra.empty()) {
    message += " (" + extra + ")";
  }
  throw TestFailure(message);
}

inline int runAllTests() {
  int failures = 0;
  for (const TestCase& testCase : testCases()) {
    try {
      testCase.function();
      std::printf("[PASS] %s\n", testCase.name.c_str());
    } catch (const std::exception& exception) {
      ++failures;
      std::printf("[FAIL] %s :: %s\n", testCase.name.c_str(),
                  exception.what());
    } catch (...) {
      ++failures;
      std::printf("[FAIL] %s :: unknown exception\n", testCase.name.c_str());
    }
  }
  std::printf("\nnas5g tests: %zu registered, %d failed\n",
              testCases().size(), failures);
  return failures == 0 ? 0 : 1;
}

}  // namespace nas5g_test

#define NAS_TEST_CONCAT_(a, b) a##b
#define NAS_TEST_CONCAT(a, b) NAS_TEST_CONCAT_(a, b)

#define NAS_TEST(name)                                                         \
  static void NAS_TEST_CONCAT(nas5g_test_body_, name)();                       \
  static nas5g_test::Registrar NAS_TEST_CONCAT(nas5g_test_registrar_, name) (  \
      #name, &NAS_TEST_CONCAT(nas5g_test_body_, name));                       \
  static void NAS_TEST_CONCAT(nas5g_test_body_, name)()

#define NAS_CHECK(condition)                                                  \
  do {                                                                         \
    if (!(condition)) {                                                       \
      nas5g_test::failCheck(#condition, __FILE__, __LINE__, "");              \
    }                                                                          \
  } while (0)

#define NAS_CHECK_MSG(condition, message)                                      \
  do {                                                                         \
    if (!(condition)) {                                                       \
      nas5g_test::failCheck(#condition, __FILE__, __LINE__, (message));       \
    }                                                                          \
  } while (0)

#define NAS_CHECK_EQ(actual, expected)                                        \
  do {                                                                         \
    auto nas5g_check_actual = (actual);                                        \
    auto nas5g_check_expected = (expected);                                   \
    if (!(nas5g_check_actual == nas5g_check_expected)) {                      \
      nas5g_test::failCheck(#actual " == " #expected, __FILE__, __LINE__,     \
                             "values differ");                                \
    }                                                                          \
  } while (0)
