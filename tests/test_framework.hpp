#pragma once

#include <exception>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// 纯 C++17 标准库的极简单元测试框架：宏注册 + 异常断言 + 汇总退出码。
namespace vtl_test {

class TestFailure : public std::exception {
public:
    explicit TestFailure(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

struct TestCase {
    std::string suite;
    std::string name;
    std::function<void()> function;
};

inline std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> registry;
    return registry;
}

struct TestRegistrar {
    TestRegistrar(const char* suite, const char* name, void (*function)()) {
        testRegistry().push_back(
            TestCase{suite, name, [function]() { function(); }});
    }
};

inline int runAllTests() {
    const std::size_t total = testRegistry().size();
    std::cout << "Running " << total << " VTL isolation unit tests...\n";
    std::size_t passed = 0;
    for (const TestCase& testCase : testRegistry()) {
        try {
            testCase.function();
            ++passed;
            std::cout << "  [PASS] " << testCase.suite << " :: "
                      << testCase.name << '\n';
        } catch (const TestFailure& failure) {
            std::cout << "  [FAIL] " << testCase.suite << " :: "
                      << testCase.name << "\n         " << failure.what() << '\n';
        } catch (const std::exception& failure) {
            std::cout << "  [ERROR] " << testCase.suite << " :: "
                      << testCase.name << "\n          " << failure.what() << '\n';
        }
    }
    std::cout << (passed == total ? "ALL TESTS PASSED (" : "TESTS FAILED (")
              << passed << '/' << total << " passed)\n";
    return passed == total ? 0 : 1;
}

[[noreturn]] inline void failCheck(const std::string& message) {
    throw TestFailure(message);
}

template <typename Actual, typename Expected>
void checkEqual(const Actual& actual, const Expected& expected,
                const char* actualExpression, const char* expectedExpression,
                const char* file, int line) {
    if (!(actual == expected)) {
        throw TestFailure(std::string(file) + ":" + std::to_string(line) +
                          " CHECK_EQ failed: " + actualExpression + " != " +
                          expectedExpression);
    }
}

} // namespace vtl_test

#define VTL_TEST(SUITE, NAME)                                                \
    static void vtl_test_function_##SUITE##_##NAME();                        \
    static ::vtl_test::TestRegistrar vtl_test_registrar_##SUITE##_##NAME(     \
        #SUITE, #NAME, &vtl_test_function_##SUITE##_##NAME);                   \
    static void vtl_test_function_##SUITE##_##NAME()

#define CHECK(CONDITION)                                                      \
    do {                                                                      \
        if (!(CONDITION)) {                                                  \
            ::vtl_test::failCheck(std::string(__FILE__) + ":" +                 \
                                  std::to_string(__LINE__) +                   \
                                  " CHECK failed: " #CONDITION);              \
        }                                                                     \
    } while (false)

#define CHECK_EQ(ACTUAL, EXPECTED)                                            \
    ::vtl_test::checkEqual((ACTUAL), (EXPECTED), #ACTUAL, #EXPECTED,          \
                           __FILE__, __LINE__)

#define CHECK_NE(ACTUAL, EXPECTED)                                            \
    do {                                                                      \
        if ((ACTUAL) == (EXPECTED)) {                                         \
            ::vtl_test::failCheck(std::string(__FILE__) + ":" +                 \
                                  std::to_string(__LINE__) +                   \
                                  " CHECK_NE failed: " #ACTUAL " == " #EXPECTED); \
        }                                                                     \
    } while (false)
