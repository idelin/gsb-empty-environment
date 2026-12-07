#pragma once

#include <cstdio>
#include <string>
#include <vector>

namespace seos_test {

struct TestCase {
    const char* name;
    void (*fn)();
};

std::vector<TestCase>& testCases();
int& checkCount();
int& failureCount();

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        testCases().push_back(TestCase{name, fn});
    }
};

void recordFailure(const char* file, int line, const std::string& expression);

}  // namespace seos_test

#define SEOS_TEST_CONCAT_IMPL(a, b) a##b
#define SEOS_TEST_CONCAT(a, b) SEOS_TEST_CONCAT_IMPL(a, b)

// 定义一个自注册测试用例：SEOS_TEST(name) { ... }
#define SEOS_TEST(name)                                                          \
    static void name();                                                          \
    namespace {                                                                  \
    const ::seos_test::Registrar SEOS_TEST_CONCAT(registrar_, name)(#name, name); \
    }                                                                            \
    static void name()

#define CHECK(condition)                                                         \
    do {                                                                         \
        ++::seos_test::checkCount();                                             \
        if (!(condition)) {                                                      \
            ::seos_test::recordFailure(__FILE__, __LINE__, #condition);          \
        }                                                                        \
    } while (0)

#define CHECK_EQ(actual, expected)                                               \
    do {                                                                         \
        auto seos_check_actual = (actual);                                       \
        auto seos_check_expected = (expected);                                  \
        ++::seos_test::checkCount();                                             \
        if (!(seos_check_actual == seos_check_expected)) {                        \
            ::seos_test::recordFailure(__FILE__, __LINE__,                        \
                std::string(#actual " == ") + #expected);                        \
        }                                                                        \
    } while (0)

#define CHECK_THROWS(expression)                                                 \
    do {                                                                         \
        bool seos_threw = false;                                                 \
        try {                                                                    \
            (void)(expression);                                                   \
        } catch (...) {                                                          \
            seos_threw = true;                                                   \
        }                                                                        \
        CHECK(seos_threw);                                                       \
    } while (0)
