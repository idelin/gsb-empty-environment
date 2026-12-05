#include "test_framework.hpp"

#include <cstdio>

int main() {
    int failed = 0;
    const auto& tests = testfw::test_registry();
    for (const auto& test : tests) {
        try {
            test.function();
            std::printf("PASS  %s\n", test.name.c_str());
        } catch (const std::exception& error) {
            ++failed;
            std::printf("FAIL  %s\n        %s\n", test.name.c_str(), error.what());
        } catch (...) {
            ++failed;
            std::printf("FAIL  %s\n        unknown exception\n", test.name.c_str());
        }
    }
    const int passed = static_cast<int>(tests.size()) - failed;
    std::printf("\n%d/%zu test cases passed\n", passed, tests.size());
    return failed == 0 ? 0 : 1;
}
