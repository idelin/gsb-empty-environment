#ifndef UDIF_GUARD_TESTS_TEST_FRAMEWORK_HPP
#define UDIF_GUARD_TESTS_TEST_FRAMEWORK_HPP

#include <cstdio>
#include <exception>
#include <functional>
#include <string>
#include <vector>

namespace dmgtest {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& test_registry() {
    static std::vector<TestCase> registry;
    return registry;
}

struct TestRegistrar {
    TestRegistrar(const char* name, std::function<void()> fn) {
        test_registry().push_back({name, std::move(fn)});
    }
};

class TestFailure : public std::exception {
public:
    explicit TestFailure(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

inline void check_true(bool condition, const char* expression,
                      const char* file, int line) {
    if (!condition) {
        throw TestFailure(std::string(file) + ":" + std::to_string(line) +
                          ": CHECK failed: " + expression);
    }
}

template <typename A, typename B>
inline void check_eq(const A& actual, const B& expected, const char* actual_expr,
                     const char* expected_expr, const char* file, int line) {
    if (!(actual == expected)) {
        throw TestFailure(std::string(file) + ":" + std::to_string(line) +
                          ": CHECK_EQ failed: " + actual_expr + " == " +
                          expected_expr);
    }
}

}  // namespace dmgtest

#define UG_CONCAT_INNER(a, b) a##b
#define UG_CONCAT(a, b) UG_CONCAT_INNER(a, b)

#define TEST_CASE(name)                                                        \
    static void UG_CONCAT(ug_test_, __LINE__)();                               \
    static ::dmgtest::TestRegistrar UG_CONCAT(ug_reg_, __LINE__)(              \
        #name, &UG_CONCAT(ug_test_, __LINE__));                                \
    static void UG_CONCAT(ug_test_, __LINE__)()

#define CHECK(cond)                                                            \
    ::dmgtest::check_true(static_cast<bool>(cond), #cond, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected)                                            \
    ::dmgtest::check_eq((actual), (expected), #actual, #expected, __FILE__,    \
                        __LINE__)

#define CHECK_THROWS(expr)                                                     \
    do {                                                                       \
        bool ug_threw = false;                                                 \
        try {                                                                  \
            (void)(expr);                                                      \
        } catch (...) {                                                        \
            ug_threw = true;                                                   \
        }                                                                      \
        ::dmgtest::check_true(ug_threw, #expr " should throw", __FILE__,       \
                              __LINE__);                                       \
    } while (0)

#endif  // UDIF_GUARD_TESTS_TEST_FRAMEWORK_HPP
