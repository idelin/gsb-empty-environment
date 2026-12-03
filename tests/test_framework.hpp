#pragma once

#include "eap_aka_prime/common.hpp"

#include <iostream>
#include <sstream>
#include <string>
#include <type_traits>

namespace eapaka_test {

class TestRunner;

inline TestRunner*& active_test_runner_ptr() {
    static TestRunner* runner = nullptr;
    return runner;
}

inline TestRunner& active_test_runner() {
    return *active_test_runner_ptr();
}

class TestRunner {
public:
    TestRunner() { active_test_runner_ptr() = this; }

    int failures() const { return failures_; }
    int checks() const { return checks_; }

    void check(bool condition, const char* expression, const char* file, int line) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "  CHECK failed: " << expression << " (" << file << ':' << line
                      << ")\n";
        }
    }

    template <typename Actual, typename Expected>
    void check_equal(const Actual& actual, const Expected& expected,
                     const char* actual_text, const char* expected_text,
                     const char* file, int line) {
        ++checks_;
        if (!(actual == expected)) {
            ++failures_;
            std::cerr << "  CHECK_EQ failed: " << actual_text << " != " << expected_text
                      << " (" << file << ':' << line << ")\n";
            std::cerr << "    actual:   " << format_value(actual) << '\n';
            std::cerr << "    expected: " << format_value(expected) << '\n';
        }
    }

    void check_status(const eapaka::Status& status, const char* expression,
                      const char* file, int line) {
        ++checks_;
        if (!status.ok()) {
            ++failures_;
            std::cerr << "  STATUS failed: " << expression << " -> "
                      << eapaka::error_message(status) << " (" << file << ':' << line
                      << ")\n";
        }
    }

private:
    template <typename T>
    static std::string format_value(const T& value) {
        std::ostringstream stream;
        if constexpr (std::is_enum<T>::value) {
            stream << static_cast<int>(value);
        } else {
            stream << value;
        }
        return stream.str();
    }

    int failures_ = 0;
    int checks_ = 0;
};

}  // namespace eapaka_test

#define EAPAKA_TEST_CHECK_2(runner, condition) \
    (runner).check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define EAPAKA_TEST_CHECK_1(condition) \
    ::eapaka_test::active_test_runner().check(static_cast<bool>(condition), #condition, \
                                               __FILE__, __LINE__)

#define EAPAKA_TEST_ARG_COUNT_IMPL(_1, _2, _3, _4, _5, count, ...) count
#define EAPAKA_TEST_ARG_COUNT(...) \
    EAPAKA_TEST_ARG_COUNT_IMPL(__VA_ARGS__, 5, 4, 3, 2, 1, 0)
#define EAPAKA_TEST_CAT_IMPL(left, right) left##right
#define EAPAKA_TEST_CAT(left, right) EAPAKA_TEST_CAT_IMPL(left, right)

#define TEST_CHECK(...)                                                                      \
    EAPAKA_TEST_CAT(EAPAKA_TEST_CHECK_, EAPAKA_TEST_ARG_COUNT(__VA_ARGS__))(__VA_ARGS__)

#define TEST_CHECK_EQ(runner, actual, expected) \
    (runner).check_equal((actual), (expected), #actual, #expected, __FILE__, __LINE__)

#define TEST_CHECK_STATUS(runner, status) \
    (runner).check_status((status), #status, __FILE__, __LINE__)
