#pragma once

#include <cstdio>
#include <functional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace sbc_test {

struct TestCase {
    const char* name;
    std::function<void()> body;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

inline int registerCase(const char* name, std::function<void()> body) {
    registry().push_back(TestCase{name, std::move(body)});
    return 0;
}

inline int& failureCount() {
    static int failures = 0;
    return failures;
}

inline int& checkCount() {
    static int checks = 0;
    return checks;
}

inline void reportFailure(const char* expression, const char* file, int line,
                          const std::string& detail) {
    ++failureCount();
    std::printf("    FAIL %s:%d  %s%s\n", file, line, expression,
                detail.empty() ? "" : ("  [" + detail + "]").c_str());
}

inline void checkTrue(bool condition, const char* expression,
                      const char* file, int line) {
    ++checkCount();
    if (!condition) {
        reportFailure(expression, file, line, "");
    }
}

template <typename A, typename B>
inline void checkEqual(const A& actual, const B& expected, const char* expression,
                       const char* file, int line) {
    ++checkCount();
    if (!(actual == expected)) {
        std::ostringstream detail;
        detail << "expected: " << expected << "  actual: " << actual;
        reportFailure(expression, file, line, detail.str());
    }
}

inline int runAll() {
    for (const TestCase& test : registry()) {
        std::printf("[ RUN  ] %s\n", test.name);
        const int before = failureCount();
        test.body();
        if (failureCount() == before) {
            std::printf("[  OK  ] %s\n", test.name);
        } else {
            std::printf("[ FAIL ] %s\n", test.name);
        }
    }
    std::printf("\n%s: %d test(s), %d check(s), %d failure(s)\n",
                failureCount() == 0 ? "ALL PASSED" : "TESTS FAILED",
                static_cast<int>(registry().size()), checkCount(), failureCount());
    return failureCount() == 0 ? 0 : 1;
}

} // namespace sbc_test

#define SBC_TEST(name)                                                          \
    static void name##_test_body();                                             \
    static const int name##_test_registered =                                  \
        ::sbc_test::registerCase(#name, &name##_test_body);                    \
    static void name##_test_body()

#define SBC_TEST_MAIN()                                                         \
    int main() { return ::sbc_test::runAll(); }

#define CHECK(condition)                                                        \
    ::sbc_test::checkTrue(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected)                                              \
    ::sbc_test::checkEqual((actual), (expected),                                \
                           "CHECK_EQ(" #actual ", " #expected ")",              \
                           __FILE__, __LINE__)
