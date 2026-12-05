#include "test_framework.hpp"

#include <cstdio>
#include <exception>

int main() {
    int failures = 0;
    int passed = 0;
    for (const auto& tc : zstd_audit_test::test_registry()) {
        try {
            tc.fn();
            ++passed;
            std::printf("[PASS] %s\n", tc.name);
        } catch (const std::exception& ex) {
            ++failures;
            std::printf("[FAIL] %s: %s\n", tc.name, ex.what());
        } catch (...) {
            ++failures;
            std::printf("[FAIL] %s: unknown exception\n", tc.name);
        }
    }
    std::printf("\n%d test cases: %d passed, %d failed\n",
                static_cast<int>(zstd_audit_test::test_registry().size()), passed, failures);
    return failures == 0 ? 0 : 1;
}
