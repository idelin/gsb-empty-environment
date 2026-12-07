#ifndef PARISC20_TEST_FRAMEWORK_HPP
#define PARISC20_TEST_FRAMEWORK_HPP

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

// Minimal dependency-free unit-test harness (C++17 standard library only).

namespace testfw {

struct TestCase {
    std::string name;
    void (*fn)();
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        registry().push_back(TestCase{name, fn});
    }
};

inline int& failure_count() {
    static int failures = 0;
    return failures;
}

inline void report_failure(const char* expression, const char* file,
                           int line) {
    ++failure_count();
    std::fprintf(stderr, "  [FAIL] %s:%d: %s\n", file, line, expression);
}

inline int run_all() {
    int executed = 0;
    for (const TestCase& tc : registry()) {
        const int before = failure_count();
        std::printf("[ RUN  ] %s\n", tc.name.c_str());
        tc.fn();
        ++executed;
        if (failure_count() == before) {
            std::printf("[ PASS ] %s\n", tc.name.c_str());
        } else {
            std::printf("[ FAIL ] %s\n", tc.name.c_str());
        }
    }
    std::printf("\n%d test(s) executed, %d assertion failure(s).\n",
                executed, failure_count());
    return failure_count() == 0 ? 0 : 1;
}

} // namespace testfw

#define TEST_CASE(name)                                                      \
    static void name();                                                      \
    static testfw::Registrar registrar_##name(#name, name);                  \
    static void name()

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            testfw::report_failure(#condition, __FILE__, __LINE__);          \
        }                                                                    \
    } while (0)

#define CHECK_EQ(actual, expected)                                           \
    do {                                                                     \
        auto actual_value = (actual);                                        \
        auto expected_value = (expected);                                    \
        if (!(actual_value == expected_value)) {                             \
            testfw::report_failure(#actual " == " #expected, __FILE__,       \
                                   __LINE__);                                \
        }                                                                    \
    } while (0)

#define CHECK_NE(actual, expected)                                           \
    do {                                                                     \
        auto actual_value = (actual);                                        \
        auto expected_value = (expected);                                    \
        if (!(actual_value != expected_value)) {                             \
            testfw::report_failure(#actual " != " #expected, __FILE__,       \
                                   __LINE__);                                \
        }                                                                    \
    } while (0)

#endif // PARISC20_TEST_FRAMEWORK_HPP
