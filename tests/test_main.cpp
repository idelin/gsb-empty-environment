#include "opal_test.hpp"

namespace opal_test {

std::vector<TestCase>& testCases() {
    static std::vector<TestCase> cases;
    return cases;
}

int& failureCount() {
    static int failures = 0;
    return failures;
}

int& checkCount() {
    static int checks = 0;
    return checks;
}

Registrar::Registrar(const char* name, void (*fn)()) {
    testCases().push_back(TestCase{name, fn});
}

void reportCheck(bool condition, const char* expression, const char* file, int line) {
    ++checkCount();
    if (!condition) {
        ++failureCount();
        std::fprintf(stderr, "  CHECK FAILED %s:%d: %s\n", file, line, expression);
    }
}

} // namespace opal_test

int main() {
    int passed = 0;
    for (const opal_test::TestCase& test : opal_test::testCases()) {
        std::printf("[ RUN  ] %s\n", test.name);
        const int failuresBefore = opal_test::failureCount();
        test.fn();
        const int failuresAfter = opal_test::failureCount();
        if (failuresAfter == failuresBefore) {
            std::printf("[ PASS ] %s\n", test.name);
            ++passed;
        } else {
            std::printf("[ FAIL ] %s (%d failed checks)\n", test.name,
                        failuresAfter - failuresBefore);
        }
    }
    std::printf("\n%d/%d test cases passed, %d checks executed, %d total failures\n",
                passed, static_cast<int>(opal_test::testCases().size()),
                opal_test::checkCount(), opal_test::failureCount());
    return opal_test::failureCount() == 0 ? 0 : 1;
}
