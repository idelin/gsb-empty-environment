#pragma once

#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace minitest {

struct TestCase {
    std::string name;
    std::function<void()> function;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

inline int register_case(const char* name, std::function<void()> function) {
    registry().push_back(TestCase{name, std::move(function)});
    return 0;
}

inline int& check_count() {
    static int count = 0;
    return count;
}

inline int& failure_count() {
    static int failures = 0;
    return failures;
}

inline void reset_counters() {
    check_count() = 0;
    failure_count() = 0;
}

inline void report_failure(const char* expression, const char* file, int line,
                          const std::string& detail) {
    ++failure_count();
    std::printf("    CHECK FAILED: %s (%s:%d)%s%s\n", expression, file, line,
                detail.empty() ? "" : " -- ", detail.empty() ? "" : detail.c_str());
}

inline std::string hex_byte(unsigned int value) {
    static const char digits[] = "0123456789abcdef";
    return std::string{digits[(value >> 4) & 0xf], digits[value & 0xf]};
}

}  // namespace minitest

#define MT_CHECK(condition)                                                                  \
    do {                                                                                     \
        ++minitest::check_count();                                                           \
        if (!(condition)) {                                                                  \
            minitest::report_failure(#condition, __FILE__, __LINE__, std::string{});         \
        }                                                                                    \
    } while (0)

#define MT_CHECK_TRUE(condition) MT_CHECK(condition)

#define MT_CHECK_EQ(actual, expected)                                                         \
    do {                                                                                     \
        ++minitest::check_count();                                                           \
        auto mt_actual = (actual);                                                           \
        auto mt_expected = (expected);                                                       \
        if (!(mt_actual == mt_expected)) {                                                   \
            minitest::report_failure(#actual " == " #expected, __FILE__, __LINE__,            \
                                     "values differ");                                       \
        }                                                                                    \
    } while (0)

#define MT_TEST(name)                                                                        \
    static void name##_mt_impl();                                                            \
    static int name##_mt_registration =                                                      \
        minitest::register_case(#name, &name##_mt_impl);                                     \
    static void name##_mt_impl()
