#include "test_framework.hpp"

#include <iostream>

int main() {
  int passed = 0;
  for (const auto& test : ::nvme_dhchap_test::registry()) {
    std::cout << "[ RUN  ] " << test.name << "\n";
    const int before = ::nvme_dhchap_test::failure_count();
    try {
      test.fn();
    } catch (const std::exception& ex) {
      ++::nvme_dhchap_test::failure_count();
      std::cerr << "  EXCEPTION " << ex.what() << "\n";
    } catch (...) {
      ++::nvme_dhchap_test::failure_count();
      std::cerr << "  EXCEPTION unknown\n";
    }
    const int failures = ::nvme_dhchap_test::failure_count() - before;
    if (failures == 0) {
      ++passed;
      std::cout << "[  OK  ] " << test.name << "\n";
    } else {
      std::cout << "[ FAIL ] " << test.name << " (" << failures
                << " check failure(s))\n";
    }
  }
  std::cout << "\n" << passed << "/"
            << ::nvme_dhchap_test::registry().size()
            << " test cases passed; "
            << ::nvme_dhchap_test::check_count() << " checks, "
            << ::nvme_dhchap_test::failure_count() << " failures\n";
  return ::nvme_dhchap_test::failure_count() == 0 ? 0 : 1;
}
