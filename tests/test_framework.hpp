#pragma once

#include <cstdio>
#include <string>
#include <vector>

namespace dctest {

struct TestCase {
    const char* name;
    void (*function)();
};

inline std::vector<TestCase>& testCases() {
    static std::vector<TestCase> cases;
    return cases;
}

struct TestRegistrar {
    TestRegistrar(const char* name, void (*function)()) {
        testCases().push_back({name, function});
    }
};

inline int& failureCount() {
    static int failures = 0;
    return failures;
}

inline int& checkCount() {
    static int checks = 0;
    return checks;
}

inline void reportCheckFailure(const char* expression, const char* file, int line,
                               const std::string& detail) {
    ++failureCount();
    std::printf("    CHECK failed at %s:%d: %s", file, line, expression);
    if (!detail.empty()) {
        std::printf(" -> %s", detail.c_str());
    }
    std::printf("\n");
}

}  // namespace dctest

#define DGUARD_TEST(NAME)                                                                      \
    static void NAME();                                                                        \
    static ::dctest::TestRegistrar registrar_##NAME(#NAME, NAME);                              \
    static void NAME()

#define DGUARD_CHECK(EXPR)                                                                     \
    do {                                                                                       \
        ++::dctest::checkCount();                                                              \
        if (!(EXPR)) {                                                                         \
            ::dctest::reportCheckFailure(#EXPR, __FILE__, __LINE__, "");                        \
        }                                                                                      \
    } while (0)

#define DGUARD_CHECK_MSG(EXPR, MESSAGE)                                                        \
    do {                                                                                       \
        ++::dctest::checkCount();                                                              \
        if (!(EXPR)) {                                                                         \
            ::dctest::reportCheckFailure(#EXPR, __FILE__, __LINE__, (MESSAGE));                 \
        }                                                                                      \
    } while (0)

#define DGUARD_CHECK_EQ(A, B)                                                                  \
    do {                                                                                       \
        auto dguardActual = (A);                                                               \
        auto dguardExpected = (B);                                                             \
        ++::dctest::checkCount();                                                              \
        if (!(dguardActual == dguardExpected)) {                                               \
            std::string dguardDetail = std::string(#A " == " #B " failed: ") +                 \
                                        std::to_string(static_cast<long long>(dguardActual)) +  \
                                        " vs " +                                               \
                                        std::to_string(                                        \
                                            static_cast<long long>(dguardExpected));           \
            ::dctest::reportCheckFailure(#A " == " #B, __FILE__, __LINE__, dguardDetail);      \
        }                                                                                      \
    } while (0)
