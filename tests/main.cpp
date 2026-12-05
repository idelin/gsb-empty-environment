#include "test_framework.hpp"

#include <cstdio>
#include <exception>

int main() {
    int passedCases = 0;
    const int totalCases = static_cast<int>(eigrpsec_test::testRegistry().size());

    std::printf("EIGRP security component test suite: %d cases\n", totalCases);

    for (const auto& testCase : eigrpsec_test::testRegistry()) {
        const int failuresBefore = eigrpsec_test::g_failureCount;
        std::printf("[ RUN  ] %s\n", testCase.name.c_str());
        try {
            testCase.function();
        } catch (const std::exception& exception) {
            ++eigrpsec_test::g_failureCount;
            std::fprintf(stderr, "  UNCAUGHT EXCEPTION: %s\n", exception.what());
        } catch (...) {
            ++eigrpsec_test::g_failureCount;
            std::fprintf(stderr, "  UNCAUGHT UNKNOWN EXCEPTION\n");
        }

        const int caseFailures = eigrpsec_test::g_failureCount - failuresBefore;
        if (caseFailures == 0) {
            ++passedCases;
            std::printf("[  OK  ] %s\n", testCase.name.c_str());
        } else {
            std::printf("[ FAIL ] %s (%d failed check(s))\n", testCase.name.c_str(),
                        caseFailures);
        }
    }

    std::printf("\n%d/%d test cases passed; %d checks, %d failed checks\n",
                passedCases, totalCases, eigrpsec_test::g_checkCount,
                eigrpsec_test::g_failureCount);

    return eigrpsec_test::g_failureCount == 0 ? 0 : 1;
}
