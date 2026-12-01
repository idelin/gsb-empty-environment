#include "test_framework.hpp"

#include <cstdlib>
#include <iostream>

namespace sepgate_test {

TestCounters& counters() {
    static TestCounters instance;
    return instance;
}

void recordCheck(bool condition, const std::string& expression, const char* file,
                 int line) {
    ++counters().checks;
    if (!condition) {
        ++counters().failures;
        std::cerr << "  CHECK FAILED " << file << ":" << line << " : " << expression
                  << "\n";
    }
}

void runTest(const char* name, void (*function)()) {
    int before = counters().failures;
    std::cout << "[ RUN  ] " << name << "\n";
    function();
    int after = counters().failures;
    if (after == before) {
        std::cout << "[  OK  ] " << name << "\n";
    } else {
        std::cout << "[ FAIL ] " << name << " (" << (after - before)
                  << " failed check(s))\n";
    }
}

int finishTests() {
    const TestCounters& totals = counters();
    std::cout << "\n========================================\n";
    std::cout << "checks=" << totals.checks << " failures=" << totals.failures << "\n";
    if (totals.failures == 0) {
        std::cout << "ALL TESTS PASSED\n";
        return 0;
    }
    std::cerr << totals.failures << " CHECK(S) FAILED\n";
    return 1;
}

} // namespace sepgate_test
