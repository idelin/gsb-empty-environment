#include "mini_test.hpp"

#include <cstdio>

namespace gnap_test {

std::vector<TestCase>& registry() {
  static std::vector<TestCase> cases;
  return cases;
}

int registerCase(const char* suite, const char* name,
                 std::function<void()> fn) {
  registry().push_back(TestCase{suite, name, std::move(fn)});
  return 0;
}

void checkTrue(bool condition, const std::string& expression,
               const char* file, int line) {
  if (!condition) {
    throw Failure(std::string(file) + ":" + std::to_string(line) +
                  ": CHECK failed: " + expression);
  }
}

}  // namespace gnap_test
