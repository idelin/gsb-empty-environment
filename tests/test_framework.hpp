#pragma once

#include <cstdio>
#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "hdcp23/bytes.hpp"

namespace hdcp23_test {

class TestFailure : public std::runtime_error {
public:
    explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

struct TestCase {
    std::string name;
    std::function<void()> function;
};

inline std::vector<TestCase>& test_cases() {
    static std::vector<TestCase> cases;
    return cases;
}

struct TestRegistrar {
    TestRegistrar(const char* name, std::function<void()> function) {
        test_cases().push_back(TestCase{name, std::move(function)});
    }
};

inline int run_all_tests() {
    int failures = 0;
    for (const TestCase& test : test_cases()) {
        try {
            test.function();
            std::printf("[PASS] %s\n", test.name.c_str());
        } catch (const TestFailure& error) {
            ++failures;
            std::printf("[FAIL] %s: %s\n", test.name.c_str(), error.what());
        } catch (const std::exception& error) {
            ++failures;
            std::printf("[FAIL] %s: unexpected exception: %s\n", test.name.c_str(), error.what());
        }
    }
    std::printf("\n%d test(s), %d failure(s)\n", static_cast<int>(test_cases().size()), failures);
    return failures == 0 ? 0 : 1;
}

}  // namespace hdcp23_test

#define HDCP_TEST_CONCAT_IMPL(a, b) a##b
#define HDCP_TEST_CONCAT(a, b) HDCP_TEST_CONCAT_IMPL(a, b)

#define HDCP_TEST(name)                                                                          \
    static void HDCP_TEST_CONCAT(hdcp_test_function_, name)();                                   \
    static ::hdcp23_test::TestRegistrar HDCP_TEST_CONCAT(hdcp_test_registrar_, name)(            \
        #name, HDCP_TEST_CONCAT(hdcp_test_function_, name));                                     \
    static void HDCP_TEST_CONCAT(hdcp_test_function_, name)()

#define CHECK(condition)                                                                         \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            throw ::hdcp23_test::TestFailure(std::string("CHECK failed: ") + #condition +        \
                                            " at " + __FILE__ + ":" + std::to_string(__LINE__));  \
        }                                                                                        \
    } while (0)

#define CHECK_EQ(actual, expected)                                                               \
    do {                                                                                         \
        const auto& check_actual = (actual);                                                     \
        const auto& check_expected = (expected);                                                 \
        if (!(check_actual == check_expected)) {                                                 \
            throw ::hdcp23_test::TestFailure(                                                    \
                std::string("CHECK_EQ failed: ") + #actual + " != " + #expected + " at " +      \
                __FILE__ + ":" + std::to_string(__LINE__));                                      \
        }                                                                                        \
    } while (0)

#define CHECK_STATUS(status)                                                                     \
    do {                                                                                         \
        const ::hdcp23::Status check_status_value = (status);                                    \
        if (!check_status_value.ok()) {                                                          \
            throw ::hdcp23_test::TestFailure(                                                    \
                std::string("CHECK_STATUS failed at ") + __FILE__ + ":" +                          \
                std::to_string(__LINE__) + " code=" +                                            \
                std::to_string(static_cast<int>(check_status_value.code)) + " " +                \
                check_status_value.message);                                                     \
        }                                                                                        \
    } while (0)

#define CHECK_THROWS_PROTOCOL(expression)                                                        \
    do {                                                                                         \
        bool hdcp_test_threw_protocol_error = false;                                            \
        try {                                                                                    \
            (void)(expression);                                                                  \
        } catch (const ::hdcp23::ProtocolError&) {                                               \
            hdcp_test_threw_protocol_error = true;                                               \
        }                                                                                        \
        if (!hdcp_test_threw_protocol_error) {                                                   \
            throw ::hdcp23_test::TestFailure(                                                    \
                std::string("CHECK_THROWS_PROTOCOL failed at ") + __FILE__ + ":" +               \
                std::to_string(__LINE__));                                                        \
        }                                                                                        \
    } while (0)
