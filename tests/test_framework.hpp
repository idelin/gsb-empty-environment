#pragma once

#include <cstdio>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace u2ftest {

struct TestCase {
    std::string name;
    std::function<void()> function;
};

std::vector<TestCase>& test_registry();

struct Registrar {
    Registrar(const char* name, std::function<void()> function) {
        test_registry().push_back(TestCase{name, std::move(function)});
    }
};

struct TestFailure : std::exception {
    std::string message;
    explicit TestFailure(std::string message_) : message(std::move(message_)) {}
    const char* what() const noexcept override { return message.c_str(); }
};

void report_failure(const char* expression, const char* file, int line,
                    const std::string& message);

template <typename Actual, typename Expected>
void check_equal(const Actual& actual, const Expected& expected, const char* expression,
                 const char* file, int line) {
    if (static_cast<bool>(actual == expected)) {
        return;
    }
    std::ostringstream stream;
    stream << "CHECK_EQUAL failed: " << expression << " evaluated to mismatch";
    report_failure(expression, file, line, stream.str());
}

int run_all_tests();

} // namespace u2ftest

#define U2F_CONCAT_INNER(a, b) a##b
#define U2F_CONCAT(a, b) U2F_CONCAT_INNER(a, b)

#define U2F_TEST(name)                                                                  \
    static void U2F_CONCAT(u2f_test_body_, __LINE__)();                                 \
    static ::u2ftest::Registrar U2F_CONCAT(u2f_test_registrar_, __LINE__)(              \
        name, &U2F_CONCAT(u2f_test_body_, __LINE__));                                   \
    static void U2F_CONCAT(u2f_test_body_, __LINE__)()

#define CHECK_TRUE(condition)                                                           \
    do {                                                                                \
        if (!(condition)) {                                                            \
            ::u2ftest::report_failure(#condition, __FILE__, __LINE__,                   \
                                      "condition is false");                            \
        }                                                                               \
    } while (0)

#define CHECK_FALSE(condition)                                                          \
    do {                                                                                \
        if (condition) {                                                               \
            ::u2ftest::report_failure(#condition, __FILE__, __LINE__,                    \
                                      "condition is true");                             \
        }                                                                               \
    } while (0)

#define CHECK_EQ(actual, expected)                                                      \
    ::u2ftest::check_equal((actual), (expected), #actual " == " #expected, __FILE__,     \
                           __LINE__)

#define CHECK_NE(actual, expected)                                                      \
    do {                                                                                \
        if (static_cast<bool>((actual) == (expected))) {                               \
            ::u2ftest::report_failure(#actual " != " #expected, __FILE__, __LINE__,     \
                                      "values are equal");                              \
        }                                                                               \
    } while (0)
