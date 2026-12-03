#pragma once

#include <cstdio>
#include <cstdlib>
#include <string>

#include "tdisp/tdisp_types.hpp"

namespace tdisp_test {

inline int& failures() {
    static int value = 0;
    return value;
}

inline int& checks() {
    static int value = 0;
    return value;
}

template <typename T>
inline void reportFailure(const char* expression, const T& value,
                          const char* file, int line) {
    ++failures();
    std::fprintf(stderr, "FAIL %s:%d: %s (actual: %s)\n", file, line,
                 expression, std::to_string(static_cast<int>(value)).c_str());
}

inline void reportFailureBool(const char* expression, const char* file,
                              int line) {
    ++failures();
    std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
}

inline int finish(const char* suite) {
    std::printf("[%s] %d checks, %d failure(s)\n", suite, checks(),
                failures());
    return failures() == 0 ? 0 : 1;
}

}  // namespace tdisp_test

#define CHECK_TRUE(expr)                                          \
    do {                                                           \
        ++tdisp_test::checks();                                    \
        if (!(expr)) {                                             \
            tdisp_test::reportFailureBool(#expr, __FILE__, __LINE__); \
        }                                                          \
    } while (0)

#define CHECK_FALSE(expr) CHECK_TRUE(!(expr))

#define CHECK_STATUS(expr, expected)                                       \
    do {                                                                    \
        ++tdisp_test::checks();                                             \
        tdisp::ValidationResult check_result = (expr);                      \
        if (check_result.status != (expected)) {                            \
            tdisp_test::reportFailure(#expr " == " #expected,               \
                                      check_result.status, __FILE__,        \
                                      __LINE__);                            \
            std::fprintf(stderr, "  detail: %s\n",                          \
                         check_result.detail.c_str());                      \
        }                                                                   \
    } while (0)

#define CHECK_OK(expr) CHECK_STATUS(expr, tdisp::TdispStatus::Ok)
