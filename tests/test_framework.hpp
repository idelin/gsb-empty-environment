#pragma once

#include <cstdio>
#include <exception>
#include <string>

namespace ncv_test {

struct Counters {
    int checks = 0;
    int failures = 0;
    int tests = 0;
};

inline Counters& counters() {
    static Counters instance;
    return instance;
}

inline void report_check_failure(const char* expression,
                                 const char* file,
                                 int line) {
    ++counters().checks;
    ++counters().failures;
    std::fprintf(stderr, "  CHECK FAILED %s:%d: %s\n", file, line, expression);
}

} // namespace ncv_test

#define NCV_CHECK(condition)                                                         \
    do {                                                                             \
        if (condition) {                                                             \
            ++::ncv_test::counters().checks;                                         \
        } else {                                                                     \
            ::ncv_test::report_check_failure(#condition, __FILE__, __LINE__);        \
        }                                                                            \
    } while (0)

#define NCV_CHECK_EQ(left, right)                                                    \
    do {                                                                             \
        const auto& ncv_left_value = (left);                                         \
        const auto& ncv_right_value = (right);                                       \
        if (ncv_left_value == ncv_right_value) {                                    \
            ++::ncv_test::counters().checks;                                         \
        } else {                                                                     \
            ::ncv_test::report_check_failure(                                        \
                #left " == " #right, __FILE__, __LINE__);                            \
        }                                                                            \
    } while (0)

#define NCV_CHECK_THROWS(expression)                                                  \
    do {                                                                             \
        bool ncv_threw = false;                                                      \
        try {                                                                        \
            (void)(expression);                                                      \
        } catch (const std::exception&) {                                            \
            ncv_threw = true;                                                        \
        } catch (...) {                                                              \
            ncv_threw = true;                                                        \
        }                                                                            \
        NCV_CHECK(ncv_threw);                                                        \
    } while (0)

#define NCV_CHECK_NO_THROW(expression)                                                \
    do {                                                                             \
        bool ncv_threw = false;                                                      \
        try {                                                                        \
            (void)(expression);                                                      \
        } catch (const std::exception& ncv_error) {                                  \
            ncv_threw = true;                                                        \
            std::fprintf(stderr, "  unexpected exception: %s\n", ncv_error.what()); \
        } catch (...) {                                                              \
            ncv_threw = true;                                                        \
        }                                                                            \
        NCV_CHECK(!ncv_threw);                                                       \
    } while (0)

#define NCV_RUN(test_function)                                                       \
    do {                                                                             \
        ::ncv_test::Counters& ncv_counters = ::ncv_test::counters();               \
        const int ncv_failures_before = ncv_counters.failures;                      \
        ++ncv_counters.tests;                                                        \
        std::printf("RUN  %s\n", #test_function);                                   \
        std::fflush(stdout);                                                         \
        bool ncv_exception = false;                                                  \
        try {                                                                        \
            test_function();                                                         \
        } catch (const std::exception& ncv_error) {                                  \
            ncv_exception = true;                                                    \
            std::fprintf(stderr, "  UNCAUGHT EXCEPTION in %s: %s\n",                \
                         #test_function, ncv_error.what());                         \
        } catch (...) {                                                              \
            ncv_exception = true;                                                    \
            std::fprintf(stderr, "  UNKNOWN EXCEPTION in %s\n", #test_function);     \
        }                                                                            \
        if (ncv_exception || ncv_counters.failures != ncv_failures_before) {        \
            std::printf("  -> FAIL\n");                                              \
        } else {                                                                     \
            std::printf("  -> ok\n");                                                \
        }                                                                            \
    } while (0)

#define NCV_TEST_SUMMARY()                                                           \
    do {                                                                             \
        const ::ncv_test::Counters& ncv_c = ::ncv_test::counters();                \
        std::printf("\n==== %d tests, %d checks, %d check failures ====\n",         \
                    ncv_c.tests, ncv_c.checks, ncv_c.failures);                     \
        return ncv_c.failures == 0 ? 0 : 1;                                         \
    } while (0)
