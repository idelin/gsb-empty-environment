#ifndef JV_TEST_FRAMEWORK_HPP
#define JV_TEST_FRAMEWORK_HPP

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace jvtest {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

inline int& failure_count() {
    static int count = 0;
    return count;
}

inline int& check_failure_count() {
    static int count = 0;
    return count;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        registry().push_back(TestCase{name, [fn]() { fn(); }});
    }
};

inline void report_check_failure(const char* file, int line,
                                 const std::string& expression) {
    ++check_failure_count();
    std::printf("    CHECK FAILED %s:%d: %s\n", file, line,
                 expression.c_str());
}

inline int run_all() {
    int failed_cases = 0;
    for (const TestCase& test : registry()) {
        const int before = check_failure_count();
        std::printf("[ RUN  ] %s\n", test.name.c_str());
        std::fflush(stdout);
        test.fn();
        const int failures = check_failure_count() - before;
        if (failures == 0) {
            std::printf("[  OK  ] %s\n", test.name.c_str());
        } else {
            ++failed_cases;
            std::printf("[ FAIL ] %s (%d check(s) failed)\n",
                        test.name.c_str(), failures);
        }
    }
    std::printf("\n%s: %zu tests, %d test case(s) failed, %d total check "
                "failure(s)\n",
                failed_cases == 0 ? "ALL TESTS PASSED" : "TESTS FAILED",
                registry().size(), failed_cases, check_failure_count());
    return failed_cases == 0 ? 0 : 1;
}

}  // namespace jvtest

#define JV_TEST(name)                                                            \
    static void name##_impl();                                                   \
    static ::jvtest::Registrar jv_registrar_##name(#name, &name##_impl);        \
    static void name##_impl()

#define JV_EXPECT(condition)                                                    \
    do {                                                                        \
        if (!(condition)) {                                                     \
            ::jvtest::report_check_failure(__FILE__, __LINE__, #condition);      \
        }                                                                       \
    } while (0)

#define JV_EXPECT_EQ(actual, expected)                                          \
    do {                                                                        \
        auto jv_actual_ = (actual);                                             \
        auto jv_expected_ = (expected);                                         \
        if (!(jv_actual_ == jv_expected_)) {                                    \
            std::string jv_expr_ = std::string(#actual) + " == " +              \
                                   #expected + " (actual=" +                    \
                                   jvtest::to_string(jv_actual_) +              \
                                   ", expected=" +                               \
                                   jvtest::to_string(jv_expected_) + ")";        \
            ::jvtest::report_check_failure(__FILE__, __LINE__, jv_expr_);        \
        }                                                                       \
    } while (0)

#define JV_REQUIRE(condition)                                                   \
    do {                                                                        \
        if (!(condition)) {                                                     \
            ::jvtest::report_check_failure(__FILE__, __LINE__, #condition);      \
            return;                                                              \
        }                                                                       \
    } while (0)

namespace jvtest {

inline std::string to_string(const std::string& value) { return value; }
inline std::string to_string(const char* value) { return std::string(value); }
inline std::string to_string(bool value) { return value ? "true" : "false"; }

template <typename T>
inline std::string to_string(const T& value) {
    return std::to_string(value);
}

}  // namespace jvtest

#endif  // JV_TEST_FRAMEWORK_HPP
