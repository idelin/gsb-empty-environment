// Minimal zero-dependency unit test framework for zstd_audit.
#pragma once

#include <cstdio>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace zstd_audit_test {

struct TestFailure : std::runtime_error {
    explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

struct TestCase {
    const char* name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& test_registry() {
    static std::vector<TestCase> registry;
    return registry;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        test_registry().push_back(TestCase{name, std::move(fn)});
    }
};

}  // namespace zstd_audit_test

#define ZA_CONCAT_INNER(a, b) a##b
#define ZA_CONCAT(a, b) ZA_CONCAT_INNER(a, b)

#define TEST_CASE(name)                                                                          \
    static void ZA_CONCAT(za_test_body_, name)();                                                \
    static ::zstd_audit_test::Registrar ZA_CONCAT(za_registrar_, name)(                          \
        #name, ZA_CONCAT(za_test_body_, name));                                                  \
    static void ZA_CONCAT(za_test_body_, name)()

#define REQUIRE(cond)                                                                             \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            throw ::zstd_audit_test::TestFailure(                                                 \
                std::string("REQUIRE failed: ") + #cond + " at " + __FILE__ + ":" +                \
                std::to_string(__LINE__));                                                        \
        }                                                                                         \
    } while (0)

#define REQUIRE_EQ(actual, expected)                                                              \
    do {                                                                                          \
        auto za_actual_ = (actual);                                                               \
        auto za_expected_ = (expected);                                                          \
        if (!(za_actual_ == za_expected_)) {                                                      \
            throw ::zstd_audit_test::TestFailure(                                                 \
                std::string("REQUIRE_EQ failed: ") + #actual + " == " + #expected +               \
                " at " + __FILE__ + ":" + std::to_string(__LINE__));                              \
        }                                                                                         \
    } while (0)

#define REQUIRE_THROWS_OR_REJECT(report_expr, code)                                               \
    do {                                                                                          \
        auto za_report_ = (report_expr);                                                          \
        bool za_found_ = false;                                                                  \
        for (const auto& za_f_ : za_report_.findings) {                                          \
            if (za_f_.code == (code)) { za_found_ = true; break; }                                \
        }                                                                                         \
        if (!za_found_) {                                                                         \
            throw ::zstd_audit_test::TestFailure(                                                 \
                std::string("expected finding ") + zstd_audit::code_name(code) +                  \
                " but report had: " + za_report_.describe());                                     \
        }                                                                                         \
    } while (0)
