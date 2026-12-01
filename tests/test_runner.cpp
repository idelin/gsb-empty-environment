#include "test_framework.hpp"

#include <cstdio>
#include <exception>
#include <utility>

namespace pdfsec_test {

std::vector<TestCase>& test_cases() {
  static std::vector<TestCase> cases;
  return cases;
}

void register_case(const char* name, std::function<void()> fn) {
  test_cases().push_back(TestCase{name, std::move(fn)});
}

void fail_check(const char* file, int line, const std::string& expression) {
  throw TestFailure(std::string(file) + ":" + std::to_string(line) +
                     ": CHECK failed: " + expression);
}

void fail_equal(const char* file, int line, const std::string& lhs_expr,
                 const std::string& rhs_expr, const std::string& lhs_value,
                 const std::string& rhs_value) {
  throw TestFailure(std::string(file) + ":" + std::to_string(line) +
                     ": CHECK_EQ failed: " + lhs_expr + " == " + rhs_expr +
                     " (actual " + lhs_value + ", expected " + rhs_value +
                     ")");
}

int run_all_tests() {
  int passed = 0;
  int failed = 0;
  for (const TestCase& test_case : test_cases()) {
    std::printf("[ RUN  ] %s\n", test_case.name.c_str());
    try {
      test_case.fn();
      std::printf("[ PASS ] %s\n", test_case.name.c_str());
      ++passed;
    } catch (const TestFailure& failure) {
      std::printf("[ FAIL ] %s\n         %s\n", test_case.name.c_str(),
                  failure.what());
      ++failed;
    } catch (const std::exception& failure) {
      std::printf("[ ERROR] %s: uncaught std::exception: %s\n",
                  test_case.name.c_str(), failure.what());
      ++failed;
    } catch (...) {
      std::printf("[ ERROR] %s: unknown exception\n",
                  test_case.name.c_str());
      ++failed;
    }
  }
  std::printf("\n==== pdfsec unit tests: %d passed, %d failed, %zu total ====\n",
              passed, failed, test_cases().size());
  return failed == 0 ? 0 : 1;
}

}  // namespace pdfsec_test

int main() { return pdfsec_test::run_all_tests(); }
