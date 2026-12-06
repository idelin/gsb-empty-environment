// Minimal zero-dependency unit test framework for cbfs_audit.
#pragma once

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace cbtest {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> registry;
    return registry;
}

inline int registerTest(const char* name, std::function<void()> fn) {
    testRegistry().push_back(TestCase{name, std::move(fn)});
    return 0;
}

inline int& failureCount() {
    static int count = 0;
    return count;
}

inline int& checkCount() {
    static int count = 0;
    return count;
}

inline const char*& currentTestName() {
    static const char* name = "";
    return name;
}

inline void reportFailure(const char* expression, const char* file, int line,
                          const std::string& detail) {
    ++failureCount();
    std::printf("    FAIL [%s] %s:%d: CHECK(%s)%s%s\n", currentTestName(), file, line,
                expression, detail.empty() ? "" : " -- ",
                detail.empty() ? "" : detail.c_str());
}

inline void checkTrue(bool condition, const char* expression, const char* file, int line,
                      const std::string& detail = {}) {
    ++checkCount();
    if (!condition) {
        reportFailure(expression, file, line, detail);
    }
}

} // namespace cbtest

#define CBFS_TEST(name)                                                                          \
    static void cbfs_test_##name();                                                              \
    static int cbfs_test_reg_##name =                                                            \
        ::cbtest::registerTest(#name, &cbfs_test_##name);                                        \
    static void cbfs_test_##name()

#define CHECK(condition)                                                                         \
    ::cbtest::checkTrue(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define CHECK_MSG(condition, detail)                                                             \
    ::cbtest::checkTrue(static_cast<bool>(condition), #condition, __FILE__, __LINE__, (detail))

#define CHECK_EQ(actual, expected)                                                               \
    do {                                                                                         \
        auto cbfs_actual_ = (actual);                                                            \
        auto cbfs_expected_ = (expected);                                                        \
        ::cbtest::checkTrue(cbfs_actual_ == cbfs_expected_,                                      \
                            #actual " == " #expected, __FILE__, __LINE__,                        \
                            std::string("actual=") + std::to_string(cbfs_actual_) +              \
                                " expected=" + std::to_string(cbfs_expected_));                \
    } while (0)
