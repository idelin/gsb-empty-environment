#include <cstdio>

#include "mini_test.hpp"

int main() {
  auto& cases = gnap_test::registry();
  std::size_t failures = 0;
  for (const gnap_test::TestCase& test : cases) {
    try {
      test.fn();
      std::printf("[PASS] %-28s %s\n", test.suite.c_str(),
                  test.name.c_str());
    } catch (const gnap_test::Failure& failure) {
      ++failures;
      std::printf("[FAIL] %-28s %s\n       %s\n", test.suite.c_str(),
                  test.name.c_str(), failure.message.c_str());
    } catch (const std::exception& ex) {
      ++failures;
      std::printf("[FAIL] %-28s %s\n       unexpected exception: %s\n",
                  test.suite.c_str(), test.name.c_str(), ex.what());
    }
  }
  std::printf("\n%zu/%zu test cases passed", cases.size() - failures,
              cases.size());
  if (failures != 0) std::printf(" (%zu failed)", failures);
  std::printf("\n");
  return failures == 0 ? 0 : 1;
}
