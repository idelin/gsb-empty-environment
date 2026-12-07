#pragma once

// Tiny dependency-free unit test registry used by uwb_sts_tests.

#include <exception>
#include <cstdio>
#include <string>
#include <vector>

namespace uwb_test {

struct TestEntry {
    const char* name;
    void (*fn)();
};

std::vector<TestEntry>& testRegistry();

struct TestRegistrar {
    TestRegistrar(const char* name, void (*fn)()) {
        testRegistry().push_back({name, fn});
    }
};

struct Counters {
    int checks = 0;
    int failures = 0;
};

Counters& counters();

void checkCondition(bool ok, const char* expression, const char* file, int line);

template <class Actual, class Expected>
void checkEqual(const Actual& actual, const Expected& expected,
                const char* actual_expression, const char* expected_expression,
                const char* file, int line) {
    ++counters().checks;
    if (!(actual == expected)) {
        ++counters().failures;
        std::fprintf(stderr, "  [EQ FAILED] %s:%d: (%s) != (%s)\n",
                     file, line, actual_expression, expected_expression);
    }
}

int runAll();

} // namespace uwb_test

#define UWB_TEST_CASE(name)                                                                 \
    static void uwb_test_case_##name();                                                     \
    static ::uwb_test::TestRegistrar uwb_test_registrar_##name(#name, &uwb_test_case_##name); \
    static void uwb_test_case_##name()

#define UWB_CHECK(condition) \
    ::uwb_test::checkCondition(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define UWB_CHECK_EQ(actual, expected) \
    ::uwb_test::checkEqual((actual), (expected), #actual, #expected, __FILE__, __LINE__)
