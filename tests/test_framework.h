#ifndef ECH_VERIFY_TESTS_TEST_FRAMEWORK_H
#define ECH_VERIFY_TESTS_TEST_FRAMEWORK_H

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace tf {

struct TestCase {
  std::string name;
  std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> r;
  return r;
}

struct Registrar {
  Registrar(const std::string& name, std::function<void()> fn) {
    registry().push_back(TestCase{name, std::move(fn)});
  }
};

inline int run_all() {
  int failures = 0;
  for (const TestCase& tc : registry()) {
    try {
      tc.fn();
      std::printf("[ PASS ] %s\n", tc.name.c_str());
    } catch (const std::exception& ex) {
      ++failures;
      std::printf("[ FAIL ] %s: %s\n", tc.name.c_str(), ex.what());
    } catch (...) {
      ++failures;
      std::printf("[ FAIL ] %s: unknown exception\n", tc.name.c_str());
    }
  }
  std::printf("\n%d tests, %d failed\n",
              static_cast<int>(registry().size()), failures);
  return failures == 0 ? 0 : 1;
}

struct AssertionError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

}  // namespace tf

#define TF_CONCAT2(a, b) a##b
#define TF_CONCAT(a, b) TF_CONCAT2(a, b)

#define TEST(name)                                                  \
  static void TF_CONCAT(tf_test_fn_, __LINE__)();                  \
  static ::tf::Registrar TF_CONCAT(tf_reg_, __LINE__)(             \
      name, &TF_CONCAT(tf_test_fn_, __LINE__));                    \
  static void TF_CONCAT(tf_test_fn_, __LINE__)()

#define CHECK(cond)                                                  \
  do {                                                               \
    if (!(cond)) {                                                   \
      throw ::tf::AssertionError(std::string("CHECK failed: ") +    \
                                 #cond + " (" + __FILE__ + ":" +    \
                                 std::to_string(__LINE__) + ")");   \
    }                                                               \
  } while (0)

#define CHECK_EQ(a, b)                                                     \
  do {                                                                     \
    auto tf_a = (a);                                                       \
    auto tf_b = (b);                                                       \
    if (!(tf_a == tf_b)) {                                                 \
      throw ::tf::AssertionError(std::string("CHECK_EQ failed: ") +       \
                                 #a " == " #b " (" + __FILE__ + ":" +     \
                                 std::to_string(__LINE__) + ")");         \
    }                                                                     \
  } while (0)

#endif  // ECH_VERIFY_TESTS_TEST_FRAMEWORK_H
