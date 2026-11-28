// Minimal self-contained test harness (no third-party frameworks).
#ifndef ZFSV_TEST_FRAMEWORK_H
#define ZFSV_TEST_FRAMEWORK_H

#include <cstdio>
#include <vector>

#include "zfsv/types.h"

namespace tfw {

struct TestCase {
    const char* name;
    void (*fn)();
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> r;
    return r;
}

inline int& check_count() {
    static int n = 0;
    return n;
}

inline int& fail_count() {
    static int n = 0;
    return n;
}

inline bool reg(const char* name, void (*fn)()) {
    registry().push_back({name, fn});
    return true;
}

inline int run_all() {
    int failed_tests = 0;
    for (const TestCase& tc : registry()) {
        const int before = fail_count();
        tc.fn();
        if (fail_count() != before) {
            ++failed_tests;
            std::printf("FAIL: %s\n", tc.name);
        } else {
            std::printf("ok:   %s\n", tc.name);
        }
    }
    std::printf("---\n%d checks, %d failures\n", check_count(), fail_count());
    return failed_tests == 0 ? 0 : 1;
}

} // namespace tfw

#define TEST_CASE(name)                                                        \
    static void name();                                                        \
    static bool name##_registered = ::tfw::reg(#name, name);                   \
    static void name()

#define CHECK(cond)                                                            \
    do {                                                                       \
        ++::tfw::check_count();                                                \
        if (!(cond)) {                                                         \
            ++::tfw::fail_count();                                             \
            std::printf("  CHECK failed %s:%d: %s\n", __FILE__, __LINE__,      \
                        #cond);                                                \
        }                                                                      \
    } while (0)

#define CHECK_EQ_U64(a, b)                                                     \
    do {                                                                       \
        ++::tfw::check_count();                                                \
        const unsigned long long va = static_cast<unsigned long long>(a);      \
        const unsigned long long vb = static_cast<unsigned long long>(b);      \
        if (va != vb) {                                                        \
            ++::tfw::fail_count();                                             \
            std::printf("  CHECK failed %s:%d: %s == %s (%llu vs %llu)\n",     \
                        __FILE__, __LINE__, #a, #b, va, vb);                   \
        }                                                                      \
    } while (0)

#define CHECK_STATUS(a, b)                                                     \
    do {                                                                       \
        ++::tfw::check_count();                                                \
        const ::zfsv::Status va = (a);                                         \
        const ::zfsv::Status vb = (b);                                         \
        if (va != vb) {                                                        \
            ++::tfw::fail_count();                                             \
            std::printf("  CHECK failed %s:%d: %s == %s (%s vs %s)\n",         \
                        __FILE__, __LINE__, #a, #b,                            \
                        ::zfsv::status_string(va),                             \
                        ::zfsv::status_string(vb));                            \
        }                                                                      \
    } while (0)

#endif // ZFSV_TEST_FRAMEWORK_H
