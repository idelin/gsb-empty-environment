// SPDX-License-Identifier: MIT
// Minimal self-contained test registry/assertions (no external test framework).
#pragma once

#include <cstdlib>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace kmip_test {

struct TestCase {
    std::string suite;
    std::string name;
    std::string qualified;
    std::function<void()> fn;
};

std::vector<TestCase>& registry();
void registerTest(const char* suite, const char* name, std::function<void()> fn);
int runAll(int argc, char** argv);

class AssertionFailure : public std::runtime_error {
public:
    AssertionFailure(const char* file, int line, const std::string& detail)
        : std::runtime_error(std::string(file) + ":" + std::to_string(line) +
                            ": assertion failed: " + detail) {}
};

struct Registrar {
    Registrar(const char* suite, const char* name, std::function<void()> fn) {
        registerTest(suite, name, std::move(fn));
    }
};

} // namespace kmip_test

// Variadic so conditions containing commas (e.g. braced initializer lists)
// are not split into multiple macro arguments.
#define KMIP_CHECK(...)                                                                          \
    do {                                                                                         \
        if (!(__VA_ARGS__)) {                                                                    \
            throw ::kmip_test::AssertionFailure(                                                 \
                __FILE__, __LINE__, std::string("check failed: ") + #__VA_ARGS__);                \
        }                                                                                        \
    } while (0)

// Comparison macro that only requires `==` (works for enum classes and all
// comparable types); the expression text plus file:line identifies the site.
#define KMIP_CHECK_EQ(a, b)                                                                      \
    do {                                                                                         \
        if (!((a) == (b))) {                                                                     \
            throw ::kmip_test::AssertionFailure(                                                 \
                __FILE__, __LINE__, std::string("EQ failed: ") + #a + " == " + #b);             \
        }                                                                                        \
    } while (0)

#define KMIP_CHECK_NE(a, b)                                                                      \
    do {                                                                                         \
        if ((a) == (b)) {                                                                        \
            throw ::kmip_test::AssertionFailure(                                                 \
                __FILE__, __LINE__, std::string("NE failed: ") + #a + " != " + #b);               \
        }                                                                                        \
    } while (0)

#define KMIP_CHECK_THROWS(EXPR, EXC)                                                             \
    do {                                                                                         \
        bool kmip_threw = false;                                                                 \
        try {                                                                                    \
            (void)(EXPR);                                                                        \
        } catch (const EXC&) {                                                                  \
            kmip_threw = true;                                                                   \
        } catch (...) {                                                                          \
            throw ::kmip_test::AssertionFailure(__FILE__, __LINE__,                              \
                                                std::string("expected ") + #EXC +                \
                                                    " from " #EXPR ", got other exception");     \
        }                                                                                        \
        if (!kmip_threw) {                                                                       \
            throw ::kmip_test::AssertionFailure(__FILE__, __LINE__,                               \
                                                std::string("expected throw ") + #EXC +           \
                                                    " from " #EXPR);                             \
        }                                                                                        \
    } while (0)

#define KMIP_TEST(SUITE, NAME)                                                                   \
    static void kmip_test_impl_##SUITE##_##NAME();                                              \
    static ::kmip_test::Registrar kmip_test_reg_##SUITE##_##NAME(                                \
        #SUITE, #NAME, kmip_test_impl_##SUITE##_##NAME);                                         \
    static void kmip_test_impl_##SUITE##_##NAME()
