// Minimal zero-dependency unit test framework for the PANA engine.
#pragma once

#include <cstdio>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace panatest {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> instances;
    return instances;
}

inline int registerTest(const char* name, std::function<void()> fn) {
    registry().push_back(TestCase{name, std::move(fn)});
    return 0;
}

struct AssertionFailure : std::exception {
    explicit AssertionFailure(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

// Format an assertion value for diagnostics: scoped/unscoped enums are printed
// as their underlying integer; everything else uses operator<<.
template <typename T>
void writeDiagnosticValue(std::ostream& os, const T& value) {
    if constexpr (std::is_enum_v<T>) {
        os << static_cast<long long>(static_cast<std::underlying_type_t<T>>(value));
    } else {
        os << value;
    }
}

inline std::string formatHex(const unsigned char* data, std::size_t length) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(length * 2);
    for (std::size_t i = 0; i < length; ++i) {
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 0x0F]);
    }
    return out;
}

}  // namespace panatest

#define PANA_TEST_CONCAT_IMPL(a, b) a##b
#define PANA_TEST_CONCAT(a, b) PANA_TEST_CONCAT_IMPL(a, b)

// Define a test function and self-register it.
#define PANA_TEST(name)                                                                  \
    static void PANA_TEST_CONCAT(pana_test_fn_, name)();                                  \
    static int PANA_TEST_CONCAT(pana_test_reg_, name) =                                   \
        ::panatest::registerTest(#name, &PANA_TEST_CONCAT(pana_test_fn_, name));          \
    static void PANA_TEST_CONCAT(pana_test_fn_, name)()

#define PANA_FAIL(message)                                                               \
    do {                                                                                 \
        std::ostringstream pana_os_;                                                     \
        pana_os_ << __FILE__ << ':' << __LINE__ << ": " << message;                      \
        throw ::panatest::AssertionFailure(pana_os_.str());                              \
    } while (0)

#define PANA_CHECK(condition)                                                            \
    do {                                                                                 \
        if (!(condition)) {                                                              \
            PANA_FAIL("CHECK failed: " #condition);                                      \
        }                                                                                \
    } while (0)

#define PANA_CHECK_EQ(actual, expected)                                                  \
    do {                                                                                 \
        auto pana_actual_ = (actual);                                                    \
        auto pana_expected_ = (expected);                                                 \
        if (!(pana_actual_ == pana_expected_)) {                                         \
            std::ostringstream pana_os_;                                                  \
            pana_os_ << __FILE__ << ':' << __LINE__ << ": CHECK_EQ failed: " #actual     \
                     << " == " #expected << " (actual=";                                \
            ::panatest::writeDiagnosticValue(pana_os_, pana_actual_);                    \
            pana_os_ << ", expected=";                                                   \
            ::panatest::writeDiagnosticValue(pana_os_, pana_expected_);                  \
            pana_os_ << ")";                                                             \
            throw ::panatest::AssertionFailure(pana_os_.str());                          \
        }                                                                                \
    } while (0)

#define PANA_CHECK_NE(actual, expected)                                                  \
    do {                                                                                 \
        auto pana_actual_ = (actual);                                                    \
        auto pana_expected_ = (expected);                                                \
        if (pana_actual_ == pana_expected_) {                                            \
            PANA_FAIL("CHECK_NE failed: " #actual " != " #expected);                    \
        }                                                                                \
    } while (0)

#define PANA_CHECK_THROWS(expression, exceptionType)                                     \
    do {                                                                                 \
        bool pana_threw_ = false;                                                        \
        try {                                                                            \
            (void)(expression);                                                          \
        } catch (const exceptionType&) {                                                 \
            pana_threw_ = true;                                                           \
        } catch (...) {                                                                  \
            PANA_FAIL("CHECK_THROWS(" #expression ", " #exceptionType                    \
                      ") threw a different exception");                                   \
        }                                                                                \
        if (!pana_threw_) {                                                              \
            PANA_FAIL("CHECK_THROWS(" #expression ", " #exceptionType ") did not throw"); \
        }                                                                                \
    } while (0)

#define PANA_CHECK_THROWS_ERROR(expression, expectedError)                               \
    do {                                                                                 \
        bool pana_threw_ = false;                                                        \
        pana::PanaError pana_error_ = pana::PanaError::Ok;                               \
        try {                                                                            \
            (void)(expression);                                                          \
        } catch (const pana::PanaException& pana_e_) {                                   \
            pana_threw_ = true;                                                          \
            pana_error_ = pana_e_.error();                                               \
        } catch (...) {                                                                  \
            PANA_FAIL("CHECK_THROWS_ERROR(" #expression ") threw non-PanaException");     \
        }                                                                                \
        if (!pana_threw_) {                                                              \
            PANA_FAIL("CHECK_THROWS_ERROR(" #expression ") did not throw");               \
        }                                                                                \
        if (pana_error_ != (expectedError)) {                                             \
            PANA_FAIL("CHECK_THROWS_ERROR(" #expression ") expected error "               \
                      << static_cast<int>(expectedError) << " ("                          \
                      << pana::errorText(expectedError) << "), got "                      \
                      << static_cast<int>(pana_error_) << " ("                            \
                      << pana::errorText(pana_error_) << ")");                            \
        }                                                                                \
    } while (0)

// Check that a ReceiveResult was rejected with the expected error code.
#define PANA_CHECK_REJECTED(result, expectedError)                                       \
    do {                                                                                 \
        const ::pana::ReceiveResult& pana_r_ = (result);                                 \
        if (pana_r_.accepted) {                                                          \
            PANA_FAIL("expected rejection with " << pana::errorText(expectedError)        \
                      << " but message was accepted");                                   \
        }                                                                                \
        if (pana_r_.error != (expectedError)) {                                          \
            PANA_FAIL("expected error " << pana::errorText(expectedError) << " ("        \
                      << static_cast<int>(expectedError) << "), got "                    \
                      << pana::errorText(pana_r_.error) << " ("                           \
                      << static_cast<int>(pana_r_.error) << "): "                        \
                      << pana_r_.errorText);                                             \
        }                                                                                \
    } while (0)
