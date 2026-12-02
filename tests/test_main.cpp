#include "test_framework.hpp"

#include <cstdlib>
#include <iostream>

int main() {
  int passed = 0;
  int failed = 0;

  for (const auto& testCase : ::s3bs_test::Registry()) {
    try {
      testCase.fn();
      ++passed;
      std::cout << "[ PASS ] " << testCase.name << '\n';
    } catch (const std::exception& ex) {
      ++failed;
      std::cout << "[ FAIL ] " << testCase.name << "\n         " << ex.what()
                << '\n';
    } catch (...) {
      ++failed;
      std::cout << "[ FAIL ] " << testCase.name << ": unknown exception\n";
    }
  }

  std::cout << "\n" << passed << " passed, " << failed << " failed, "
            << ::s3bs_test::Registry().size() << " total\n";
  return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
