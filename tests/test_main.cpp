#include "support/test_framework.hpp"

#include <cstdio>

namespace knxtest {

std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> registry;
    return registry;
}

TestRegistrar::TestRegistrar(const char* name, void (*function)()) {
    testRegistry().push_back(TestCase{name, function});
}

void checkTrue(bool condition, const char* expression, const char* file,
               int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", file, line,
                     expression);
        throw TestFailure(std::string("check failed: ") + expression);
    }
}

}  // namespace knxtest

int main() {
    int passed = 0;
    int failed = 0;

    std::printf("knx_firewall test suite - %zu test case(s)\n",
                knxtest::testRegistry().size());

    for (const knxtest::TestCase& testCase : knxtest::testRegistry()) {
        std::printf("[RUN ] %s\n", testCase.name);
        try {
            testCase.function();
            std::printf("[PASS] %s\n", testCase.name);
            ++passed;
        } catch (const std::exception& exception) {
            std::printf("[FAIL] %s: %s\n", testCase.name, exception.what());
            ++failed;
        } catch (...) {
            std::printf("[FAIL] %s: unknown exception\n", testCase.name);
            ++failed;
        }
    }

    std::printf("\n==== %d passed, %d failed ====\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
