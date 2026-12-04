#ifndef CRAMFS_GUARD_TEST_FRAMEWORK_HPP
#define CRAMFS_GUARD_TEST_FRAMEWORK_HPP

#include <cstdio>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace testfw {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

inline int registerTest(const std::string& name, std::function<void()> fn) {
    registry().push_back(TestCase{name, std::move(fn)});
    return 0;
}

class AssertionError : public std::exception {
public:
    explicit AssertionError(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }
private:
    std::string message_;
};

inline void fail(const char* file, int line, const std::string& expression,
                 const std::string& detail = {}) {
    std::ostringstream out;
    out << file << ":" << line << " assertion failed: " << expression;
    if (!detail.empty()) out << " (" << detail << ")";
    throw AssertionError(out.str());
}

template <typename A, typename B>
std::string compareDetail(const A& actual, const B& expected) {
    std::ostringstream out;
    out << "actual=" << actual << " expected=" << expected;
    return out.str();
}

}  // namespace testfw

#define TESTFW_CONCAT_IMPL(a, b) a##b
#define TESTFW_CONCAT(a, b) TESTFW_CONCAT_IMPL(a, b)

#define TEST(name)                                                            \
    static void testfw_test_##name();                                         \
    static const int TESTFW_CONCAT(testfw_reg_, name) =                      \
        ::testfw::registerTest(#name, &testfw_test_##name);                   \
    static void testfw_test_##name()

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                   \
            ::testfw::fail(__FILE__, __LINE__, #condition);                    \
        }                                                                      \
    } while (0)

#define CHECK_MSG(condition, message)                                          \
    do {                                                                       \
        if (!(condition)) {                                                   \
            ::testfw::fail(__FILE__, __LINE__, #condition, (message));        \
        }                                                                      \
    } while (0)

#define CHECK_EQ(actual, expected)                                            \
    do {                                                                       \
        auto testfw_actual_ = (actual);                                       \
        auto testfw_expected_ = (expected);                                   \
        if (!(testfw_actual_ == testfw_expected_)) {                          \
            ::testfw::fail(__FILE__, __LINE__, "actual == expected",           \
                           ::testfw::compareDetail(testfw_actual_,             \
                                                   testfw_expected_));          \
        }                                                                      \
    } while (0)

#define CHECK_NE(actual, expected)                                            \
    do {                                                                       \
        auto testfw_actual_ = (actual);                                       \
        auto testfw_expected_ = (expected);                                   \
        if (testfw_actual_ == testfw_expected_) {                             \
            ::testfw::fail(__FILE__, __LINE__, "actual != expected",          \
                           ::testfw::compareDetail(testfw_actual_,             \
                                                   testfw_expected_));          \
        }                                                                      \
    } while (0)

#define CHECK_GE(actual, expected)                                            \
    do {                                                                       \
        auto testfw_actual_ = (actual);                                       \
        auto testfw_expected_ = (expected);                                   \
        if (!(testfw_actual_ >= testfw_expected_)) {                          \
            ::testfw::fail(__FILE__, __LINE__, "actual >= expected",          \
                           ::testfw::compareDetail(testfw_actual_,             \
                                                   testfw_expected_));          \
        }                                                                      \
    } while (0)

#define CHECK_LE(actual, expected)                                            \
    do {                                                                       \
        auto testfw_actual_ = (actual);                                       \
        auto testfw_expected_ = (expected);                                   \
        if (!(testfw_actual_ <= testfw_expected_)) {                          \
            ::testfw::fail(__FILE__, __LINE__, "actual <= expected",          \
                           ::testfw::compareDetail(testfw_actual_,             \
                                                   testfw_expected_));          \
        }                                                                      \
    } while (0)

#endif
