#ifndef MPK_AUDIT_TEST_FRAMEWORK_HPP
#define MPK_AUDIT_TEST_FRAMEWORK_HPP

#include <cstdio>
#include <string>
#include <vector>

namespace mpk_audit_test {

struct TestCase {
  std::string name;
  void (*fn)();
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> cases;
  return cases;
}

struct Registrar {
  Registrar(const char* name, void (*fn)()) {
    registry().push_back(TestCase{name, fn});
  }
};

inline int& failureCount() {
  static int failures = 0;
  return failures;
}

inline std::string& currentCase() {
  static std::string name;
  return name;
}

inline void reportFailure(const char* expression, const char* file, int line) {
  ++failureCount();
  std::printf("  [FAIL] %s:%d: %s (in %s)\n", file, line, expression,
              currentCase().c_str());
}

inline int runAll() {
  for (const TestCase& test : registry()) {
    currentCase() = test.name;
    std::printf("[ RUN  ] %s\n", test.name.c_str());
    test.fn();
    std::printf("[ PASS ] %s\n", test.name.c_str());
  }

  const int total = static_cast<int>(registry().size());
  const int failed = failureCount();
  std::printf("\n%d test(s), %d passed, %d failed\n", total,
              total - failed, failed);
  return failed == 0 ? 0 : 1;
}

} // namespace mpk_audit_test

#define TEST_CASE(name)                                                      \
  static void name();                                                        \
  static ::mpk_audit_test::Registrar registrar_##name(#name, name);          \
  static void name()

#define CHECK(condition)                                                     \
  do {                                                                       \
    if (!(condition)) {                                                      \
      ::mpk_audit_test::reportFailure(#condition, __FILE__, __LINE__);       \
    }                                                                        \
  } while (0)

#define CHECK_EQ(actual, expected)                                           \
  do {                                                                       \
    auto actual_value = (actual);                                            \
    auto expected_value = (expected);                                        \
    if (!(actual_value == expected_value)) {                                 \
      ::mpk_audit_test::reportFailure(#actual " == " #expected, __FILE__,    \
                                      __LINE__);                             \
    }                                                                        \
  } while (0)

#endif // MPK_AUDIT_TEST_FRAMEWORK_HPP
