#pragma once

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace minitest {

struct Case {
    std::string name;
    std::function<void()> function;
};

std::vector<Case>& cases();
void add_case(const char* name, std::function<void()> function);
int run_all();

extern int g_checks;
extern int g_failures;

}  // namespace minitest

#define PACE_CHECK(condition)                                                    \
    do {                                                                         \
        ++minitest::g_checks;                                                    \
        if (!(condition)) {                                                      \
            ++minitest::g_failures;                                              \
            std::printf("    [FAIL] CHECK(%s) @ %s:%d\n", #condition,           \
                        __FILE__, __LINE__);                                     \
        }                                                                        \
    } while (0)

#define PACE_CHECK_EQ(actual, expected)                                         \
    do {                                                                         \
        ++minitest::g_checks;                                                    \
        auto pace_actual_ = (actual);                                            \
        auto pace_expected_ = (expected);                                         \
        if (!(pace_actual_ == pace_expected_)) {                                 \
            ++minitest::g_failures;                                              \
            std::printf("    [FAIL] CHECK_EQ(%s, %s) @ %s:%d\n", #actual,       \
                        #expected, __FILE__, __LINE__);                           \
        }                                                                        \
    } while (0)

#define PACE_TEST(name)                                                          \
    static void name();                                                          \
    namespace {                                                                  \
    struct Registrar_##name {                                                    \
        Registrar_##name() { minitest::add_case(#name, &name); }                 \
    } registrar_##name;                                                          \
    }                                                                            \
    static void name()
