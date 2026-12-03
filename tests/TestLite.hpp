// Minimal dependency-free test registration framework.

#pragma once

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <string>
#include <vector>

#include "vsafe/VsafeCommon.hpp"

namespace testlite {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

std::vector<TestCase>& cases();
int& checkCount();
int& failureCount();

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        cases().push_back(TestCase{name, std::move(fn)});
    }
};

inline int runAll() {
    int passed = 0;
    for (const TestCase& test : cases()) {
        const int beforeFailures = failureCount();
        const int beforeChecks = checkCount();
        std::printf("[ RUN  ] %s\n", test.name.c_str());
        try {
            test.fn();
        } catch (const std::exception& ex) {
            ++failureCount();
            std::printf("  EXCEPTION: %s\n", ex.what());
        } catch (...) {
            ++failureCount();
            std::printf("  EXCEPTION: unknown\n");
        }
        const int ranChecks = checkCount() - beforeChecks;
        const int newFailures = failureCount() - beforeFailures;
        if (newFailures == 0) {
            ++passed;
            std::printf("[  OK  ] %s (%d checks)\n", test.name.c_str(), ranChecks);
        } else {
            std::printf("[ FAIL ] %s (%d failed check(s))\n", test.name.c_str(),
                         newFailures);
        }
    }
    std::printf("\n========================================\n");
    std::printf("Tests: %d passed, %d failed\n", passed,
                static_cast<int>(cases().size()) - passed);
    std::printf("Checks: %d total, %d failed\n", checkCount(), failureCount());
    return failureCount() == 0 ? 0 : 1;
}

} // namespace testlite

#define TL_CAT_IMPL(a, b) a##b
#define TL_CAT(a, b) TL_CAT_IMPL(a, b)

#define TEST_CASE(name)                                                                  \
    static void TL_CAT(testlite_case_body_, __LINE__)();                                 \
    static ::testlite::Registrar TL_CAT(testlite_registrar_, __LINE__)(                 \
        name, &TL_CAT(testlite_case_body_, __LINE__));                                   \
    static void TL_CAT(testlite_case_body_, __LINE__)()

#define TL_CHECK(cond)                                                                   \
    do {                                                                                 \
        ++::testlite::checkCount();                                                      \
        if (!(cond)) {                                                                   \
            ++::testlite::failureCount();                                                 \
            std::printf("  CHECK failed: %s\n    at %s:%d\n", #cond, __FILE__,            \
                        __LINE__);                                                       \
        }                                                                                \
    } while (0)

#define TL_CHECK_EQ(actual, expected)                                                    \
    do {                                                                                 \
        auto tl_actual_ = (actual);                                                       \
        auto tl_expected_ = (expected);                                                   \
        ++::testlite::checkCount();                                                      \
        if (!(tl_actual_ == tl_expected_)) {                                            \
            ++::testlite::failureCount();                                                 \
            std::printf("  CHECK_EQ failed: %s == %s\n    actual=0x%llx expected=0x%llx\n" \
                        "    at %s:%d\n",                                                \
                        #actual, #expected,                                              \
                        static_cast<unsigned long long>(tl_actual_),                     \
                        static_cast<unsigned long long>(tl_expected_), __FILE__,          \
                        __LINE__);                                                       \
        }                                                                                \
    } while (0)

#define TL_CHECK_ERROR(report, expected)                                                 \
    do {                                                                                 \
        const auto& tl_report_ = (report);                                               \
        ++::testlite::checkCount();                                                      \
        if (tl_report_.error != (expected)) {                                            \
            ++::testlite::failureCount();                                                 \
            std::printf("  CHECK_ERROR failed: expected %s (%d), got %s (%d): %s\n"       \
                        "    at %s:%d\n",                                                \
                        ::vsafe::toString(expected), static_cast<int>(expected),          \
                        ::vsafe::toString(tl_report_.error),                             \
                        static_cast<int>(tl_report_.error),                              \
                        tl_report_.message.c_str(), __FILE__, __LINE__);                  \
        }                                                                                \
    } while (0)

#define TL_CHECK_OK(report)                                                              \
    do {                                                                                 \
        const auto& tl_report_ = (report);                                               \
        ++::testlite::checkCount();                                                      \
        if (!tl_report_.ok()) {                                                          \
            ++::testlite::failureCount();                                                 \
            std::printf("  CHECK_OK failed: %s (%d): %s\n    at %s:%d\n",               \
                        ::vsafe::toString(tl_report_.error),                             \
                        static_cast<int>(tl_report_.error),                              \
                        tl_report_.message.c_str(), __FILE__, __LINE__);                  \
        }                                                                                \
    } while (0)
