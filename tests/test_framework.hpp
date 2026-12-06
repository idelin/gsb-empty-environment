#pragma once

#include <cstdio>
#include <functional>
#include <string>
#include <type_traits>
#include <vector>

#include "bacnet/clause24/bytes.hpp"
#include "bacnet/clause24/result.hpp"

namespace bctest {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        registry().push_back(TestCase{name, std::move(fn)});
    }
};

struct Counters {
    int checks = 0;
    int failures = 0;
};

inline thread_local Counters* current = nullptr;

inline void reportCheckFailure(const char* expression, const char* file, int line) {
    std::printf("    CHECK failed: %s (%s:%d)\n", expression, file, line);
}

inline void printValue(bool value) { std::printf("%s", value ? "true" : "false"); }
inline void printValue(char value) { std::printf("%d", static_cast<int>(value)); }
inline void printValue(unsigned char value) { std::printf("%u", static_cast<unsigned>(value)); }
inline void printValue(signed char value) { std::printf("%d", static_cast<int>(value)); }
inline void printValue(short value) { std::printf("%d", static_cast<int>(value)); }
inline void printValue(unsigned short value) { std::printf("%u", static_cast<unsigned>(value)); }
inline void printValue(int value) { std::printf("%d", value); }
inline void printValue(unsigned int value) { std::printf("%u", value); }
inline void printValue(long value) { std::printf("%ld", static_cast<long>(value)); }
inline void printValue(unsigned long value) { std::printf("%lu", static_cast<unsigned long>(value)); }
inline void printValue(long long value) { std::printf("%lld", static_cast<long long>(value)); }
inline void printValue(unsigned long long value) { std::printf("%llu", static_cast<unsigned long long>(value)); }
inline void printValue(const char* value) { std::printf("\"%s\"", value); }
inline void printValue(const std::string& value) { std::printf("\"%s\"", value.c_str()); }
inline void printValue(bacnet::clause24::Error value) {
    std::printf("%s", bacnet::clause24::errorName(value));
}
inline void printValue(const bacnet::clause24::Bytes& value) {
    std::printf("Bytes(%zu)=%s", value.size(),
                bacnet::clause24::toHex(bacnet::clause24::ByteView(value)).c_str());
}

template <typename T>
inline void printValue(const T& value) {
    if constexpr (std::is_enum<T>::value) {
        std::printf("enum(%lld)",
                    static_cast<long long>(static_cast<std::underlying_type_t<T>>(value)));
    } else {
        std::printf("<unprintable>");
    }
}

template <typename A, typename B>
inline void reportEqFailure(const A& a, const B& b, const char* exprA,
                            const char* exprB, const char* file, int line) {
    std::printf("    CHECK_EQ failed: %s == %s\n", exprA, exprB);
    std::printf("      left  = ");
    printValue(a);
    std::printf("\n      right = ");
    printValue(b);
    std::printf("\n      (%s:%d)\n", file, line);
}

} // namespace bctest

#define BCTEST_CAT2(a, b) a##b
#define BCTEST_CAT(a, b) BCTEST_CAT2(a, b)

#define TEST_CASE(name)                                                          \
    static void BCTEST_CAT(bc_test_fn_, __LINE__)();                            \
    static ::bctest::Registrar BCTEST_CAT(bc_reg_, __LINE__)(                  \
        name, &BCTEST_CAT(bc_test_fn_, __LINE__));                              \
    static void BCTEST_CAT(bc_test_fn_, __LINE__)()

#define CHECK(condition)                                                        \
    do {                                                                        \
        ++::bctest::current->checks;                                            \
        if (!(condition)) {                                                     \
            ++::bctest::current->failures;                                      \
            ::bctest::reportCheckFailure(#condition, __FILE__, __LINE__);        \
        }                                                                       \
    } while (0)

#define CHECK_EQ(left, right)                                                   \
    do {                                                                        \
        ++::bctest::current->checks;                                            \
        /* Store by value: operands may be references into short-lived          \
           temporaries (e.g. Result<T>::value() on a temporary Result). */      \
        const auto bc_left = (left);                                            \
        const auto bc_right = (right);                                          \
        if (!(bc_left == bc_right)) {                                          \
            ++::bctest::current->failures;                                      \
            ::bctest::reportEqFailure(bc_left, bc_right, #left, #right,         \
                                      __FILE__, __LINE__);                      \
        }                                                                       \
    } while (0)

#define CHECK_TRUE(condition) CHECK(condition)
#define CHECK_FALSE(condition) CHECK(!(condition))
