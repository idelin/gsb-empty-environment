#include "test_framework.hpp"

namespace seos_test {

std::vector<TestCase>& testCases() {
    static std::vector<TestCase> cases;
    return cases;
}

int& checkCount() {
    static int count = 0;
    return count;
}

int& failureCount() {
    static int failures = 0;
    return failures;
}

void recordFailure(const char* file, int line, const std::string& expression) {
    ++failureCount();
    std::printf("  CHECK FAILED %s:%d: %s\n", file, line, expression.c_str());
}

}  // namespace seos_test

int main() {
    int failedCases = 0;
    for (const seos_test::TestCase& testCase : seos_test::testCases()) {
        int failuresBefore = seos_test::failureCount();
        std::printf("[ RUN  ] %s\n", testCase.name);
        testCase.fn();
        if (seos_test::failureCount() > failuresBefore) {
            ++failedCases;
            std::printf("[ FAIL ] %s\n", testCase.name);
        } else {
            std::printf("[ PASS ] %s\n", testCase.name);
        }
    }
    std::printf("\n==== %d checks, %d check failures, %zu cases, %d failed cases ====\n",
                seos_test::checkCount(), seos_test::failureCount(),
                seos_test::testCases().size(), failedCases);
    return failedCases == 0 ? 0 : 1;
}
