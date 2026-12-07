#include "test_framework.hpp"

#include <cstdlib>

namespace arc_test {

std::vector<TestCase>& registry() {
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

int runAll() {
    int passed_cases = 0;
    for (const TestCase& test : registry()) {
        const int failures_before = failureCount();
        std::cout << "[ RUN  ] " << test.name << '\n';
        try {
            test.fn();
        } catch (const std::exception& ex) {
            reportFailure("test", 0, std::string("uncaught exception: ") + ex.what());
        } catch (...) {
            reportFailure("test", 0, "uncaught unknown exception");
        }
        if (failureCount() == failures_before) {
            ++passed_cases;
            std::cout << "[  OK  ] " << test.name << '\n';
        } else {
            std::cout << "[ FAIL ] " << test.name << '\n';
        }
    }

    std::cout << "\n========================================\n";
    std::cout << "cases: " << passed_cases << "/" << registry().size() << " passed\n";
    std::cout << "checks: " << checkCount() << " total, " << failureCount() << " failed\n";
    std::cout << "========================================\n";
    return failureCount() == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

} // namespace arc_test

int main() {
    return arc_test::runAll();
}
