#pragma once

#include <cstdio>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace amf3_test {

struct TestCase {
    std::string name;
    std::function<void()> run;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registration {
    Registration(const char* name, void (*function)()) {
        registry().push_back(TestCase{name, [function] { function(); }});
    }
};

class AssertionFailure : public std::exception {
public:
    explicit AssertionFailure(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }
private:
    std::string message_;
};

inline void checkTruth(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        std::ostringstream stream;
        stream << "CHECK failed: " << expression << " (" << file << ":" << line << ")";
        throw AssertionFailure(stream.str());
    }
}

template <typename Actual, typename Expected>
void checkEqual(const Actual& actual, const Expected& expected, const char* actualText,
                const char* expectedText, const char* file, int line) {
    if (!(actual == expected)) {
        std::ostringstream stream;
        stream << "CHECK_EQ failed: " << actualText << " != " << expectedText << " ("
               << file << ":" << line << ")";
        throw AssertionFailure(stream.str());
    }
}

}  // namespace amf3_test

#define AMF3_TEST_CONCAT_INNER(a, b) a##b
#define AMF3_TEST_CONCAT(a, b) AMF3_TEST_CONCAT_INNER(a, b)

// Defines a registered test case.  Usage: TEST_CASE(NAME) { ... }
#define TEST_CASE(NAME)                                                                       \
    static void AMF3_TEST_CONCAT(amf3_test_case_, NAME)();                                   \
    static ::amf3_test::Registration AMF3_TEST_CONCAT(amf3_test_reg_, NAME)(                 \
        #NAME, &AMF3_TEST_CONCAT(amf3_test_case_, NAME));                                     \
    static void AMF3_TEST_CONCAT(amf3_test_case_, NAME)()

#define CHECK(condition)                                                                      \
    ::amf3_test::checkTruth(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected)                                                            \
    ::amf3_test::checkEqual((actual), (expected), #actual, #expected, __FILE__, __LINE__)

#define CHECK_THROWS_CODE(expression, expectedCode)                                           \
    do {                                                                                      \
        bool amf3_caught_ = false;                                                            \
        ::amf3::ErrorCode amf3_code_ = ::amf3::ErrorCode::Ok;                                 \
        try {                                                                                 \
            (void)(expression);                                                              \
        } catch (const ::amf3::Amf3Error& error) {                                            \
            amf3_caught_ = true;                                                              \
            amf3_code_ = error.code();                                                        \
        }                                                                                     \
        if (!amf3_caught_) {                                                                  \
            throw ::amf3_test::AssertionFailure(                                              \
                std::string("expected Amf3Error from ") + #expression + " but none was thrown"); \
        }                                                                                     \
        if (amf3_code_ != (expectedCode)) {                                                   \
            std::ostringstream amf3_stream_;                                                  \
            amf3_stream_ << "expected error code " << ::amf3::errorCodeName((expectedCode))    \
                         << " but got " << ::amf3::errorCodeName(amf3_code_);                 \
            throw ::amf3_test::AssertionFailure(amf3_stream_.str());                          \
        }                                                                                     \
    } while (0)

#define CHECK_THROWS_ANY(expression)                                                          \
    do {                                                                                      \
        bool amf3_caught_ = false;                                                            \
        try {                                                                                 \
            (void)(expression);                                                              \
        } catch (const ::amf3::Amf3Error&) {                                                  \
            amf3_caught_ = true;                                                              \
        }                                                                                     \
        if (!amf3_caught_) {                                                                  \
            throw ::amf3_test::AssertionFailure(                                              \
                std::string("expected Amf3Error from ") + #expression + " but none was thrown"); \
        }                                                                                     \
    } while (0)
