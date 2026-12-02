// Minimal zero-dependency unit test harness (no third-party test framework).
#pragma once

#include "pivguard/result.hpp"

#include <exception>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace minitest {

struct TestCase {
    std::string name;
    std::function<void()> body;
};

std::vector<TestCase>& registry();

int registerCase(const char* name, std::function<void()> body);

class TestFailure : public std::runtime_error {
public:
    explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

inline std::string location(const char* file, int line) {
    std::ostringstream out;
    out << file << ':' << line;
    return out.str();
}

}  // namespace minitest

#define PIV_TEST_CONCAT_(a, b) a##b
#define PIV_TEST_CONCAT(a, b) PIV_TEST_CONCAT_(a, b)

#define PIV_TEST(name)                                                                 \
    static void PIV_TEST_CONCAT(piv_test_body_, name)();                              \
    static int PIV_TEST_CONCAT(piv_test_reg_, name) = ::minitest::registerCase(       \
        #name, &PIV_TEST_CONCAT(piv_test_body_, name));                              \
    static void PIV_TEST_CONCAT(piv_test_body_, name)()

#define CHECK(condition)                                                              \
    do {                                                                              \
        if (!(condition)) {                                                           \
            throw ::minitest::TestFailure(                                            \
                std::string("CHECK failed: ") + #condition + " at " +                \
                ::minitest::location(__FILE__, __LINE__));                            \
        }                                                                             \
    } while (0)

#define CHECK_EQ(actual, expected)                                                     \
    do {                                                                              \
        auto piv_check_actual_ = (actual);                                           \
        auto piv_check_expected_ = (expected);                                       \
        if (!(piv_check_actual_ == piv_check_expected_)) {                            \
            std::ostringstream piv_check_out_;                                        \
            piv_check_out_ << "CHECK_EQ failed: " #actual " == " #expected            \
                           << " at " << ::minitest::location(__FILE__, __LINE__);      \
            throw ::minitest::TestFailure(piv_check_out_.str());                      \
        }                                                                             \
    } while (0)

#define CHECK_NE(actual, expected)                                                     \
    do {                                                                              \
        auto piv_check_actual_ = (actual);                                           \
        auto piv_check_expected_ = (expected);                                       \
        if (piv_check_actual_ == piv_check_expected_) {                               \
            throw ::minitest::TestFailure(                                            \
                std::string("CHECK_NE failed: ") + #actual + " != " #expected +      \
                " at " + ::minitest::location(__FILE__, __LINE__));                   \
        }                                                                             \
    } while (0)

#define CHECK_OK(result)                                                              \
    do {                                                                              \
        auto piv_check_result_ = (result);                                           \
        if (!piv_check_result_.ok()) {                                                \
            throw ::minitest::TestFailure(                                            \
                std::string("CHECK_OK failed: ") + piv_check_result_.toString() +     \
                " at " + ::minitest::location(__FILE__, __LINE__));                   \
        }                                                                             \
    } while (0)

#define CHECK_CODE(result, expectedCode)                                              \
    do {                                                                              \
        auto piv_check_result_ = (result);                                           \
        if (piv_check_result_.code != (expectedCode)) {                               \
            std::ostringstream piv_check_out_;                                        \
            piv_check_out_ << "CHECK_CODE failed: expected "                          \
                           << pivguard::errorCodeName(expectedCode) << " but got "    \
                           << pivguard::errorCodeName(piv_check_result_.code)        \
                           << " (" << piv_check_result_.reason << ") at "             \
                           << ::minitest::location(__FILE__, __LINE__);               \
            throw ::minitest::TestFailure(piv_check_out_.str());                      \
        }                                                                             \
    } while (0)
