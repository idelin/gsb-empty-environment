#pragma once

#include <cmath>
#include <cstdio>
#include <exception>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace minitest {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        registry().push_back(TestCase{name, [fn]() { fn(); }});
    }
};

inline int& failureCount() {
    static int count = 0;
    return count;
}

inline int& checkCount() {
    static int count = 0;
    return count;
}

class CheckFailure : public std::exception {
public:
    explicit CheckFailure(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

inline void fail(const std::string& message) {
    ++failureCount();
    throw CheckFailure(message);
}

inline void checkTrue(bool condition, const char* expression, const char* file,
                      int line) {
    ++checkCount();
    if (!condition) {
        fail(std::string("CHECK failed: ") + expression + " at " + file + ":" +
             std::to_string(line));
    }
}

template <typename A, typename B>
inline void checkEq(const A& actual, const B& expected, const char* actualExpr,
                    const char* expectedExpr, const char* file, int line) {
    ++checkCount();
    if (!(actual == expected)) {
        fail(std::string("CHECK_EQ failed: ") + actualExpr + " == " + expectedExpr +
             " at " + file + ":" + std::to_string(line) + " [actual=" +
             std::to_string(static_cast<long long>(actual)) + ", expected=" +
             std::to_string(static_cast<long long>(expected)) + "]");
    }
}

inline int runAll() {
    int passed = 0;
    for (const TestCase& tc : registry()) {
        std::cout << "[ RUN  ] " << tc.name << '\n';
        try {
            tc.fn();
            ++passed;
            std::cout << "[  OK  ] " << tc.name << '\n';
        } catch (const CheckFailure& e) {
            std::cerr << "[ FAIL ] " << tc.name << ": " << e.what() << '\n';
        } catch (const std::exception& e) {
            ++failureCount();
            std::cerr << "[ ERROR] " << tc.name << ": " << e.what() << '\n';
        }
    }
    std::cout << "\n========================================\n";
    std::cout << "Tests: " << passed << " passed, "
              << (registry().size() - static_cast<std::size_t>(passed))
              << " failed; checks executed: " << checkCount() << '\n';
    return failureCount() == 0 ? 0 : 1;
}

}  // namespace minitest

#define MINI_TEST_CONCAT_INNER(a, b) a##b
#define MINI_TEST_CONCAT(a, b) MINI_TEST_CONCAT_INNER(a, b)

#define TEST(name)                                                             \
    static void MINI_TEST_CONCAT(mini_test_fn_, name)();                       \
    static ::minitest::Registrar MINI_TEST_CONCAT(mini_test_reg_, name)(       \
        #name, &MINI_TEST_CONCAT(mini_test_fn_, name));                        \
    static void MINI_TEST_CONCAT(mini_test_fn_, name)()

#define CHECK(cond)                                                            \
    ::minitest::checkTrue(static_cast<bool>(cond), #cond, __FILE__, __LINE__)

#define CHECK_EQ(a, b)                                                         \
    ::minitest::checkEq((a), (b), #a, #b, __FILE__, __LINE__)

#define CHECK_STR_EQ(a, b)                                                     \
    do {                                                                       \
        ++::minitest::checkCount();                                            \
        std::string mini_actual_ = (a);                                        \
        std::string mini_expected_ = (b);                                      \
        if (mini_actual_ != mini_expected_) {                                  \
            ::minitest::fail(std::string("CHECK_STR_EQ failed at ") +           \
                             __FILE__ + ":" + std::to_string(__LINE__) +         \
                             "\n  actual  : " + mini_actual_ +                 \
                             "\n  expected: " + mini_expected_);               \
        }                                                                      \
    } while (0)

#define CHECK_THROWS(expr)                                                     \
    do {                                                                       \
        bool mini_threw_ = false;                                              \
        try {                                                                  \
            (void)(expr);                                                      \
        } catch (...) {                                                        \
            mini_threw_ = true;                                                \
        }                                                                      \
        if (!mini_threw_) {                                                    \
            ::minitest::fail(std::string("CHECK_THROWS failed: ") + #expr +      \
                             " did not throw at " + __FILE__ + ":" +            \
                             std::to_string(__LINE__));                         \
        }                                                                      \
    } while (0)
