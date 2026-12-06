#include <cstdio>

#include "test_framework.hpp"

int main() {
    int failedCases = 0;
    int totalChecks = 0;
    int totalFailures = 0;

    for (const auto& testCase : bctest::registry()) {
        bctest::Counters counters;
        bctest::current = &counters;
        std::printf("[ RUN  ] %s\n", testCase.name.c_str());
        testCase.fn();
        totalChecks += counters.checks;
        totalFailures += counters.failures;
        if (counters.failures != 0) {
            ++failedCases;
            std::printf("[ FAIL ] %s (%d checks, %d failures)\n",
                        testCase.name.c_str(), counters.checks, counters.failures);
        } else {
            std::printf("[ PASS ] %s (%d checks)\n", testCase.name.c_str(),
                        counters.checks);
        }
    }

    std::printf("\n%d test cases, %d checks, %d failures\n",
                static_cast<int>(bctest::registry().size()), totalChecks,
                totalFailures);
    return failedCases == 0 ? 0 : 1;
}
