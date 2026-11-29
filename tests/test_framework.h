#ifndef AUDIT_GUARD_TEST_FRAMEWORK_H
#define AUDIT_GUARD_TEST_FRAMEWORK_H

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace ag_test {

struct TestCase {
  std::string name;
  std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> cases;
  return cases;
}

struct Registrar {
  Registrar(const std::string& name, std::function<void()> fn) {
    registry().push_back(TestCase{name, std::move(fn)});
  }
};

inline int run_all() {
  int failed = 0;
  for (const TestCase& tc : registry()) {
    try {
      tc.fn();
      std::printf("[ PASS ] %s\n", tc.name.c_str());
    } catch (const std::exception& ex) {
      std::printf("[ FAIL ] %s: %s\n", tc.name.c_str(), ex.what());
      ++failed;
    }
  }
  std::printf("\n%zu tests, %d failure(s)\n", registry().size(), failed);
  return failed == 0 ? 0 : 1;
}

} // namespace ag_test

#define AG_CONCAT_INNER(a, b) a##b
#define AG_CONCAT(a, b) AG_CONCAT_INNER(a, b)

#define TEST_CASE(name)                                                      \
  static void AG_CONCAT(ag_test_fn_, __LINE__)();                            \
  static ::ag_test::Registrar AG_CONCAT(ag_test_reg_, __LINE__)(             \
      name, &AG_CONCAT(ag_test_fn_, __LINE__));                              \
  static void AG_CONCAT(ag_test_fn_, __LINE__)()

#define AG_CHECK(cond)                                                       \
  do {                                                                       \
    if (!(cond)) {                                                           \
      throw std::runtime_error(std::string(__FILE__) + ":" +                 \
                               std::to_string(__LINE__) +                   \
                               " CHECK failed: " #cond);                    \
    }                                                                        \
  } while (0)

#define AG_CHECK_EQ(a, b)                                                    \
  do {                                                                       \
    auto ag_lhs = (a);                                                       \
    auto ag_rhs = (b);                                                       \
    if (!(ag_lhs == ag_rhs)) {                                               \
      throw std::runtime_error(std::string(__FILE__) + ":" +                 \
                               std::to_string(__LINE__) +                   \
                               " CHECK_EQ failed: " #a " == " #b);          \
    }                                                                        \
  } while (0)

#endif // AUDIT_GUARD_TEST_FRAMEWORK_H
