#pragma once

#include "krb_fast/krb_fast.hpp"

#include <cstdio>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace kftest {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

inline int& total_checks() {
    static int value = 0;
    return value;
}

inline int& total_failures() {
    static int value = 0;
    return value;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        registry().push_back(TestCase{name, std::move(fn)});
    }
};

inline void reportCheck(bool condition, const std::string& description,
                       const char* file, int line) {
    ++total_checks();
    if (!condition) {
        ++total_failures();
        std::printf("    CHECK FAILED at %s:%d: %s\n", file, line, description.c_str());
    }
}

template <typename A, typename B>
inline void reportEq(const A& actual, const B& expected, const char* actual_expr,
                     const char* expected_expr, const char* file, int line) {
    ++total_checks();
    if (!(actual == expected)) {
        ++total_failures();
        std::ostringstream out;
        out << "CHECK_EQ FAILED at " << file << ":" << line << ": " << actual_expr
            << " != " << expected_expr << " (actual=" << actual << ", expected=" << expected << ")";
        std::printf("    %s\n", out.str().c_str());
    }
}

}  // namespace kftest

#define KF_TEST(name)                                                                              \
    static void kf_test_body_##name();                                                           \
    static kftest::Registrar kf_registrar_##name(#name, kf_test_body_##name);                    \
    static void kf_test_body_##name()

#define CHECK(cond) kftest::reportCheck(static_cast<bool>(cond), #cond, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected)                                                                 \
    kftest::reportEq((actual), (expected), #actual, #expected, __FILE__, __LINE__)

#define CHECK_TRUE(cond) CHECK(cond)

#define CHECK_THROWS_DER(expr, expected_code)                                                      \
    do {                                                                                           \
        bool kf_threw = false;                                                                     \
        krb_fast::DerErrorCode kf_code = krb_fast::DerErrorCode::EmptyInput;                     \
        try {                                                                                      \
            (void)(expr);                                                                          \
        } catch (const krb_fast::DerError& kf_error) {                                             \
            kf_threw = true;                                                                       \
            kf_code = kf_error.code();                                                             \
        }                                                                                          \
        kftest::reportCheck(kf_threw, "expected DerError from " #expr, __FILE__, __LINE__);        \
        kftest::reportCheck(kf_code == (expected_code),                                            \
                            "DerError code mismatch for " #expr, __FILE__, __LINE__);              \
    } while (0)

#define CHECK_THROWS_ANY(expr)                                                                     \
    do {                                                                                           \
        bool kf_threw = false;                                                                     \
        try {                                                                                      \
            (void)(expr);                                                                          \
        } catch (...) {                                                                            \
            kf_threw = true;                                                                       \
        }                                                                                          \
        kftest::reportCheck(kf_threw, "expected exception from " #expr, __FILE__, __LINE__);      \
    } while (0)
