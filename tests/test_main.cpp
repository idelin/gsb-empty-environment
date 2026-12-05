#include "test_framework.hpp"

#include <cstdio>
#include <exception>

int main() {
    int failures = 0;
    const auto& cases = dmgtest::test_registry();
    for (const dmgtest::TestCase& test_case : cases) {
        try {
            test_case.fn();
            std::printf("[PASS] %s\n", test_case.name.c_str());
        } catch (const std::exception& error) {
            ++failures;
            std::printf("[FAIL] %s\n    %s\n", test_case.name.c_str(),
                        error.what());
        } catch (...) {
            ++failures;
            std::printf("[FAIL] %s\n    unknown exception\n",
                        test_case.name.c_str());
        }
    }
    std::printf("\n%zu test case(s) executed, %d failed\n", cases.size(),
                failures);
    return failures == 0 ? 0 : 1;
}
