#include "test_util.hpp"

#include <exception>

int main() {
  int ran = 0;
  for (const acme_test::TestCase& testCase : acme_test::registry()) {
    std::printf("[ RUN  ] %s\n", testCase.name);
    try {
      testCase.fn();
      ++ran;
    } catch (const std::exception& ex) {
      ++acme_test::stats().failures;
      std::printf("    EXCEPTION in %s: %s\n", testCase.name, ex.what());
    } catch (...) {
      ++acme_test::stats().failures;
      std::printf("    EXCEPTION (unknown) in %s\n", testCase.name);
    }
  }

  const acme_test::RunStats& stats = acme_test::stats();
  std::printf("\n========================================\n");
  std::printf("tests registered: %zu, ran: %d, checks: %d, failures: %d\n",
              acme_test::registry().size(), ran, stats.checks, stats.failures);
  if (stats.failures == 0) {
    std::printf("ALL TESTS PASSED\n");
    return 0;
  }
  std::printf("TESTS FAILED\n");
  return 1;
}
