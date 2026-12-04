#include "test_framework.hpp"

#include <exception>
#include <iostream>

int main() {
  int passed = 0;
  for (const testfw::TestCase& test : testfw::state().tests) {
    long before = testfw::state().failures;
    std::cout << "[ RUN  ] " << test.name << "\n";
    try {
      test.function();
    } catch (const std::exception& ex) {
      testfw::reportFailure("test", 0,
                            std::string("Test threw uncaught exception: ") + ex.what());
    } catch (...) {
      testfw::reportFailure("test", 0, "Test threw an unknown exception");
    }
    if (testfw::state().failures == before) {
      ++passed;
      std::cout << "[  OK  ] " << test.name << "\n";
    } else {
      std::cout << "[ FAIL ] " << test.name << "\n";
    }
  }

  std::cout << "\n" << passed << "/" << testfw::state().tests.size()
            << " test cases passed, "
            << testfw::state().checks << " checks, " << testfw::state().failures
            << " failed checks\n";
  return testfw::state().failures == 0 ? 0 : 1;
}
