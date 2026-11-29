#include <exception>
#include <iostream>

#include "test_framework.hpp"

int main() {
    int failures = 0;
    for (const test::TestCase& test_case : test::registry()) {
        try {
            test_case.fn();
            std::cout << "[PASS] " << test_case.name << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cout << "[FAIL] " << test_case.name << ": " << error.what()
                      << '\n';
        } catch (...) {
            ++failures;
            std::cout << "[FAIL] " << test_case.name
                      << ": unknown exception\n";
        }
    }
    std::cout << test::registry().size() << " tests, " << failures
              << " failures\n";
    return failures == 0 ? 0 : 1;
}
