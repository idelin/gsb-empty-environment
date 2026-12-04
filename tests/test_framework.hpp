// Minimal zero-dependency unit test framework for xz_audit.
#pragma once

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace xztest {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase> &test_registry() {
    static std::vector<TestCase> registry;
    return registry;
}

inline int &failure_count() {
    static int failures = 0;
    return failures;
}

inline int &check_count() {
    static int checks = 0;
    return checks;
}

inline void register_test(const char *name, std::function<void()> fn) {
    test_registry().push_back(TestCase{name, std::move(fn)});
}

struct Registrar {
    Registrar(const char *name, std::function<void()> fn) {
        register_test(name, std::move(fn));
    }
};

inline int run_all() {
    int passed = 0;
    for (const auto &tc : test_registry()) {
        const int before = failure_count();
        std::printf("[ RUN  ] %s\n", tc.name.c_str());
        tc.fn();
        if (failure_count() == before) {
            std::printf("[  OK  ] %s\n", tc.name.c_str());
            ++passed;
        } else {
            std::printf("[ FAIL ] %s\n", tc.name.c_str());
        }
    }
    std::printf("\n==== %d/%zu test cases passed, %d checks, %d failures ====\n",
                passed, test_registry().size(), check_count(),
                failure_count());
    return failure_count() == 0 ? 0 : 1;
}

} // namespace xztest

#define XZ_TEST(name)                                                            \
    static void name##_xz_test_impl();                                           \
    static ::xztest::Registrar registrar_##name(#name,                          \
                                                 name##_xz_test_impl);          \
    static void name##_xz_test_impl()

#define XZ_CHECK(cond)                                                          \
    do {                                                                         \
        ++::xztest::check_count();                                               \
        if (!(cond)) {                                                           \
            ++::xztest::failure_count();                                         \
            std::printf("    XZ_CHECK failed: %s (%s:%d)\n", #cond, __FILE__,   \
                        __LINE__);                                               \
        }                                                                        \
    } while (0)

#define XZ_CHECK_EQ(actual, expected)                                           \
    do {                                                                         \
        auto xz_check_actual_ = (actual);                                        \
        auto xz_check_expected_ = (expected);                                    \
        ++::xztest::check_count();                                               \
        if (!(xz_check_actual_ == xz_check_expected_)) {                          \
            ++::xztest::failure_count();                                         \
            std::printf("    XZ_CHECK_EQ failed: %s == %s\n"                    \
                        "      actual:   %llu\n"                                 \
                        "      expected: %llu (%s:%d)\n",                       \
                        #actual, #expected,                                     \
                        static_cast<unsigned long long>(xz_check_actual_),       \
                        static_cast<unsigned long long>(xz_check_expected_),     \
                        __FILE__, __LINE__);                                     \
        }                                                                        \
    } while (0)

#define XZ_CHECK_NE(actual, expected)                                           \
    do {                                                                         \
        auto xz_check_actual_ = (actual);                                        \
        auto xz_check_expected_ = (expected);                                    \
        ++::xztest::check_count();                                               \
        if (xz_check_actual_ == xz_check_expected_) {                             \
            ++::xztest::failure_count();                                         \
            std::printf("    XZ_CHECK_NE failed: %s != %s (%s:%d)\n", #actual,   \
                        #expected, __FILE__, __LINE__);                          \
        }                                                                        \
    } while (0)
