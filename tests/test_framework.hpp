#pragma once

#include <cstdio>
#include <exception>
#include <functional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

// Minimal zero-dependency test harness for the tcfq test suite.

namespace tcfq_test {

namespace detail {

template <typename T>
inline std::string format_value(const T& value) {
    if constexpr (std::is_enum_v<T>) {
        return std::to_string(
            static_cast<long long>(static_cast<std::underlying_type_t<T>>(value)));
    } else if constexpr (std::is_arithmetic_v<T>) {
        return std::to_string(static_cast<long long>(value));
    } else {
        return "<non-scalar>";
    }
}

} // namespace detail

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& test_cases() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        test_cases().push_back(TestCase{name, std::move(fn)});
    }
};

inline int g_checks = 0;
inline int g_failures = 0;

inline void report_failure(const char* file, int line, const std::string& detail) {
    ++g_failures;
    std::printf("    [FAIL] %s:%d  %s\n", file, line, detail.c_str());
}

} // namespace tcfq_test

#define TCFQ_PP_CAT2(a, b) a##b
#define TCFQ_PP_CAT(a, b) TCFQ_PP_CAT2(a, b)

#define TEST_CASE(name)                                                                          \
    static void TCFQ_PP_CAT(tcfq_case_fn_, __LINE__)();                                         \
    static ::tcfq_test::Registrar TCFQ_PP_CAT(tcfq_case_reg_, __LINE__)(                        \
        name, &TCFQ_PP_CAT(tcfq_case_fn_, __LINE__));                                            \
    static void TCFQ_PP_CAT(tcfq_case_fn_, __LINE__)()

#define CHECK(cond)                                                                              \
    do {                                                                                         \
        ++::tcfq_test::g_checks;                                                                 \
        if (!(cond)) {                                                                           \
            ::tcfq_test::report_failure(__FILE__, __LINE__, #cond);                             \
        }                                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                                           \
    do {                                                                                         \
        ++::tcfq_test::g_checks;                                                                 \
        auto tcfq_lhs_ = (a);                                                                    \
        auto tcfq_rhs_ = (b);                                                                    \
        if (!(tcfq_lhs_ == tcfq_rhs_)) {                                                         \
            const std::string tcfq_detail_ =                                                    \
                std::string(#a) + " == " + #b + " | " +                                         \
                ::tcfq_test::detail::format_value(tcfq_lhs_) + " vs " +                         \
                ::tcfq_test::detail::format_value(tcfq_rhs_);                                   \
            ::tcfq_test::report_failure(__FILE__, __LINE__, tcfq_detail_);                       \
        }                                                                                        \
    } while (0)

#define CHECK_NEAR(actual, expected, tolerance)                                                 \
    do {                                                                                         \
        ++::tcfq_test::g_checks;                                                                 \
        const double tcfq_actual_ = static_cast<double>(actual);                               \
        const double tcfq_expected_ = static_cast<double>(expected);                             \
        const double tcfq_tol_ = static_cast<double>(tolerance);                                \
        double tcfq_diff_ = tcfq_actual_ - tcfq_expected_;                                     \
        if (tcfq_diff_ < 0.0) {                                                                 \
            tcfq_diff_ = -tcfq_diff_;                                                           \
        }                                                                                        \
        if (tcfq_diff_ > tcfq_tol_) {                                                           \
            char tcfq_buf_[320];                                                                 \
            std::snprintf(tcfq_buf_, sizeof(tcfq_buf_),                                          \
                          "%s ~= %s | actual=%.6g expected=%.6g diff=%.6g tol=%.6g", #actual,  \
                          #expected, tcfq_actual_, tcfq_expected_, tcfq_diff_, tcfq_tol_);      \
            ::tcfq_test::report_failure(__FILE__, __LINE__, tcfq_buf_);                          \
        }                                                                                        \
    } while (0)

#define TCFQ_TEST_MAIN()                                                                         \
    int main() {                                                                                \
        int failed_cases = 0;                                                                    \
        for (const ::tcfq_test::TestCase& test_case : ::tcfq_test::test_cases()) {             \
            std::printf("[ RUN  ] %s\n", test_case.name.c_str());                                \
            const int failures_before = ::tcfq_test::g_failures;                                  \
            try {                                                                                \
                test_case.fn();                                                                  \
            } catch (const std::exception& ex) {                                                 \
                ::tcfq_test::report_failure(__FILE__, __LINE__,                                  \
                                            std::string("uncaught exception: ") + ex.what());    \
            } catch (...) {                                                                      \
                ::tcfq_test::report_failure(__FILE__, __LINE__, "uncaught unknown exception");   \
            }                                                                                    \
            if (::tcfq_test::g_failures != failures_before) {                                    \
                ++failed_cases;                                                                  \
                std::printf("[ FAIL ] %s\n", test_case.name.c_str());                            \
            } else {                                                                             \
                std::printf("[ PASS ] %s\n", test_case.name.c_str());                            \
            }                                                                                    \
        }                                                                                        \
        std::printf("\n%d checks, %d failed checks, %d failed case(s)\n",                        \
                    ::tcfq_test::g_checks, ::tcfq_test::g_failures, failed_cases);              \
        return (::tcfq_test::g_failures != 0 || failed_cases != 0) ? 1 : 0;                     \
    }
