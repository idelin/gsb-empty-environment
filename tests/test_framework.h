#ifndef TPMATTEST_TESTS_TEST_FRAMEWORK_H
#define TPMATTEST_TESTS_TEST_FRAMEWORK_H

#include <cstdio>
#include <cstdlib>
#include <string>

namespace tpmattest_test {

struct TestState {
    int checks = 0;
    int failures = 0;
};

inline TestState& state() {
    static TestState instance;
    return instance;
}

inline void reportFailure(const char* expression, const char* file, int line) {
    ++state().failures;
    std::printf("  FAIL: %s (%s:%d)\n", expression, file, line);
}

template <typename T, typename U>
void checkEqual(const T& actual, const U& expected, const char* actual_text,
                const char* expected_text, const char* file, int line) {
    ++state().checks;
    if (!(actual == static_cast<T>(expected))) {
        ++state().failures;
        std::printf("  FAIL: %s == %s (%s:%d)\n", actual_text, expected_text, file, line);
    }
}

inline void checkTrue(bool condition, const char* expression,
                      const char* file, int line) {
    ++state().checks;
    if (!condition) {
        reportFailure(expression, file, line);
    }
}

inline int runGroup(const char* name, void (*group)()) {
    const int before = state().failures;
    std::printf("[ RUN  ] %s\n", name);
    group();
    if (state().failures == before) {
        std::printf("[ PASS ] %s\n", name);
        return 0;
    }
    std::printf("[ FAIL ] %s\n", name);
    return 1;
}

}  // namespace tpmattest_test

#define CHECK_TRUE(expr) \
    ::tpmattest_test::checkTrue((expr), #expr, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected) \
    ::tpmattest_test::checkEqual((actual), (expected), #actual, #expected, \
                                 __FILE__, __LINE__)

#define TEST_GROUP(name)                                          \
    namespace {                                                   \
    void name();                                                  \
    const int name##_registered = [] {                            \
        (void)name;                                               \
        return 0;                                                 \
    }();                                                          \
    }                                                             \
    void name()

#define RUN_GROUP(name) ::tpmattest_test::runGroup(#name, name)

#endif  // TPMATTEST_TESTS_TEST_FRAMEWORK_H
