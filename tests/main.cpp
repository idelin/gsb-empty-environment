#include "test_framework.hpp"

#include <cstdio>

int main() {
    int failures = 0;
    const auto& registry = hgtest::testRegistry();
    std::printf("hevc_guard unit tests: %zu registered\n", registry.size());
    for (const hgtest::TestCase& testCase : registry) {
        try {
            testCase.fn();
            std::printf("[PASS] %s\n", testCase.name.c_str());
        } catch (const std::exception& ex) {
            ++failures;
            std::printf("[FAIL] %s: %s\n", testCase.name.c_str(), ex.what());
        } catch (...) {
            ++failures;
            std::printf("[FAIL] %s: unknown exception\n",
                        testCase.name.c_str());
        }
    }
    std::printf("\n%zu test(s) run, %d failure(s)\n", registry.size(),
                failures);
    return failures == 0 ? 0 : 1;
}
