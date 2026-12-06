#include "test_framework.hpp"

int main() {
    int passed = 0;
    int failed = 0;

    for (const auto& test_case : rail50159_test::testCases()) {
        try {
            test_case.function();
            ++passed;
            std::cout << "[PASS] " << test_case.name << '\n';
        } catch (const std::exception& error) {
            ++failed;
            std::cerr << "[FAIL] " << test_case.name << ": " << error.what() << '\n';
        }
    }

    std::cout << "\nrail50159 tests: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
