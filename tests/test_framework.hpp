#ifndef PTAN_TEST_FRAMEWORK_HPP
#define PTAN_TEST_FRAMEWORK_HPP

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace ptan_test {

struct TestCase {
  std::string name;
  std::function<void()> run;
};

inline std::vector<TestCase> &testRegistry() {
  static std::vector<TestCase> registry;
  return registry;
}

inline int &failureCount() {
  static int failures = 0;
  return failures;
}

inline int &checkCount() {
  static int checks = 0;
  return checks;
}

inline void reportCheck(bool condition, const char *expression,
                        const char *file, int line) {
  ++checkCount();
  if (!condition) {
    ++failureCount();
    std::printf("  CHECK FAILED %s:%d: %s\n", file, line, expression);
  }
}

struct TestRegistrar {
  TestRegistrar(const char *name, void (*function)()) {
    testRegistry().push_back(
        TestCase{name, [function]() { function(); }});
  }
};

} // namespace ptan_test

#define PTAN_CHECK(expression)                                                 \
  ::ptan_test::reportCheck(static_cast<bool>(expression), #expression,          \
                           __FILE__, __LINE__)

#define PTAN_TEST_CONCAT_IMPL(a, b) a##b
#define PTAN_TEST_CONCAT(a, b) PTAN_TEST_CONCAT_IMPL(a, b)

#define PTAN_TEST(name)                                                        \
  static void PTAN_TEST_CONCAT(ptan_test_body_, name)();                       \
  static ::ptan_test::TestRegistrar PTAN_TEST_CONCAT(ptan_test_reg_, name)(    \
      #name, &PTAN_TEST_CONCAT(ptan_test_body_, name));                       \
  static void PTAN_TEST_CONCAT(ptan_test_body_, name)()

#endif // PTAN_TEST_FRAMEWORK_HPP
