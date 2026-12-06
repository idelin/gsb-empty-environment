#pragma once

#include <cstdio>
#include <exception>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "shim6/error.hpp"

namespace shim6test {

class TestFailure : public std::exception {
public:
    explicit TestFailure(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

struct TestCase {
    std::string name;
    std::function<void()> function;
};

inline std::vector<TestCase>& testCases() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> function) {
        testCases().push_back(TestCase{name, std::move(function)});
    }
};

inline int runAllTests() {
    int failures = 0;
    for (const TestCase& test : testCases()) {
        try {
            test.function();
            std::printf("[PASS] %s\n", test.name.c_str());
        } catch (const TestFailure& failure) {
            ++failures;
            std::printf("[FAIL] %s: %s\n", test.name.c_str(), failure.what());
        } catch (const std::exception& exception) {
            ++failures;
            std::printf("[FAIL] %s: unexpected exception: %s\n", test.name.c_str(),
                        exception.what());
        }
    }
    std::printf("\n%zu test(s), %d failure(s)\n", testCases().size(), failures);
    return failures == 0 ? 0 : 1;
}

} // namespace shim6test

#define SHIM_TEST(name)                                                                          \
    static void shim_test_##name();                                                             \
    static shim6test::Registrar shim_registrar_##name(#name,                                    \
                                                      []() { shim_test_##name(); });            \
    static void shim_test_##name()

#define SHIM_CHECK(condition)                                                                    \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            throw shim6test::TestFailure(std::string("check failed: ") + #condition + " at " + \
                                         __FILE__ + ":" + std::to_string(__LINE__));             \
        }                                                                                        \
    } while (0)

#define SHIM_CHECK_EQ(left, right)                                                               \
    do {                                                                                         \
        auto shim_check_left = (left);                                                          \
        auto shim_check_right = (right);                                                        \
        if (!(shim_check_left == shim_check_right)) {                                            \
            throw shim6test::TestFailure(std::string("equality failed: ") + #left + " == " +    \
                                          #right + " at " + __FILE__ + ":" +                   \
                                          std::to_string(__LINE__));                            \
        }                                                                                        \
    } while (0)

#define SHIM_CHECK_OK(result)                                                                   \
    do {                                                                                         \
        const auto& shim_check_result = (result);                                                \
        if (!shim_check_result.ok()) {                                                            \
            throw shim6test::TestFailure(std::string("expected success: ") + #result +          \
                                         " error=" + shim6::errorName(shim_check_result.error()) + \
                                         " " + shim_check_result.message() + " at " + __FILE__ + \
                                         ":" + std::to_string(__LINE__));                       \
        }                                                                                        \
    } while (0)

#define SHIM_CHECK_ERROR(result, expected_error)                                                \
    do {                                                                                         \
        auto shim_check_result = (result);                                                       \
        if (shim_check_result.ok()) {                                                            \
            throw shim6test::TestFailure(std::string("expected error ") +                       \
                                          shim6::errorName(expected_error) + " from " + #result); \
        }                                                                                        \
        if (shim_check_result.error() != (expected_error)) {                                    \
            throw shim6test::TestFailure(std::string("expected error ") +                        \
                                          shim6::errorName(expected_error) + ", got " +          \
                                          shim6::errorName(shim_check_result.error()) + " at " + \
                                          __FILE__ + ":" + std::to_string(__LINE__));           \
        }                                                                                        \
    } while (0)
