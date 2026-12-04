#include "test_framework.hpp"

#include <iostream>

namespace whart_test {
namespace {

int failures = 0;

}  // namespace

std::vector<Case>& cases() {
  static std::vector<Case> instance;
  return instance;
}

void report_failure(const char* file, int line, const std::string& message) {
  ++failures;
  std::cerr << file << ":" << line << ": CHECK failed: " << message << "\n";
}

int run_all() {
  int executed = 0;
  for (const Case& test : cases()) {
    std::cout << "[ RUN      ] " << test.name << "\n";
    test.function();
    ++executed;
  }
  if (failures == 0) {
    std::cout << "[  PASSED  ] " << executed << " test cases\n";
    return 0;
  }
  std::cout << "[  FAILED  ] " << failures << " check(s) across " << executed
            << " test cases\n";
  return 1;
}

}  // namespace whart_test
