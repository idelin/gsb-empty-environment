#pragma once

// Minimal zero-dependency unit test framework for rdma_guard.

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <type_traits>
#include <string>
#include <vector>

namespace mini_test {

struct AssertionFailure : std::exception {
    std::string message;
    explicit AssertionFailure(std::string msg) : message(std::move(msg)) {}
    const char* what() const noexcept override { return message.c_str(); }
};

struct TestCase {
    std::string name;
    std::function<void()> function;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

inline int registerCase(const char* name, std::function<void()> function) {
    registry().push_back(TestCase{name, std::move(function)});
    return 0;
}

inline int runAll() {
    int failures = 0;
    int passed = 0;
    std::printf("rdma_guard unit tests: %zu cases\n", registry().size());
    for (const TestCase& test : registry()) {
        try {
            test.function();
            ++passed;
            std::printf("  [PASS] %s\n", test.name.c_str());
        } catch (const AssertionFailure& failure) {
            ++failures;
            std::printf("  [FAIL] %s\n         %s\n", test.name.c_str(),
                        failure.message.c_str());
        } catch (const std::exception& error) {
            ++failures;
            std::printf("  [FAIL] %s\n         unexpected exception: %s\n",
                        test.name.c_str(), error.what());
        }
    }
    std::printf("----------------------------------------\n");
    std::printf("%d passed, %d failed, %zu total\n", passed, failures,
                registry().size());
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

[[noreturn]] inline void fail(const char* file, int line,
                              const std::string& expression) {
    std::ostringstream out;
    out << file << ":" << line << " assertion failed: " << expression;
    throw AssertionFailure(out.str());
}

template <typename T>
std::string toDisplay(const T& value) {
    std::ostringstream out;
    if constexpr (std::is_enum<T>::value) {
        out << static_cast<long long>(static_cast<typename std::underlying_type<T>::type>(value));
    } else {
        out << value;
    }
    return out.str();
}

template <typename A, typename B>
std::string compareMessage(const char* lhs_text, const char* rhs_text,
                           const A& lhs, const B& rhs) {
    std::ostringstream out;
    out << "CHECK_EQ(" << lhs_text << ", " << rhs_text << ") failed: "
        << toDisplay(lhs) << " != " << toDisplay(rhs);
    return out.str();
}

}  // namespace mini_test

#define MG_CONCAT_IMPL(a, b) a##b
#define MG_CONCAT(a, b) MG_CONCAT_IMPL(a, b)

#define TEST_CASE(name)                                                        \
    static void MG_CONCAT(mg_test_body_, __LINE__)();                          \
    static int MG_CONCAT(mg_test_reg_, __LINE__) =                             \
        ::mini_test::registerCase(name,                                        \
                                  &MG_CONCAT(mg_test_body_, __LINE__));         \
    static void MG_CONCAT(mg_test_body_, __LINE__)()

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                   \
            ::mini_test::fail(__FILE__, __LINE__, "CHECK(" #condition ")");   \
        }                                                                      \
    } while (0)

#define CHECK_EQ(lhs, rhs)                                                     \
    do {                                                                       \
        auto mg_lhs = (lhs);                                                   \
        auto mg_rhs = (rhs);                                                   \
        if (!(mg_lhs == mg_rhs)) {                                             \
            throw ::mini_test::AssertionFailure(                                \
                ::mini_test::compareMessage(#lhs, #rhs, mg_lhs, mg_rhs));      \
        }                                                                      \
    } while (0)

#define CHECK_NE(lhs, rhs)                                                     \
    do {                                                                       \
        auto mg_lhs = (lhs);                                                   \
        auto mg_rhs = (rhs);                                                   \
        if (!(mg_lhs != mg_rhs)) {                                             \
            throw ::mini_test::AssertionFailure(                                \
                std::string("CHECK_NE(" #lhs ", " #rhs ") failed: both = ") +  \
                ::mini_test::toDisplay(mg_lhs));                              \
        }                                                                      \
    } while (0)

#define CHECK_TRUE(condition) CHECK(condition)
