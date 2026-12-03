#pragma once

#include <cstdio>
#include <vector>

namespace opal_test {

struct TestCase {
    const char* name;
    void (*fn)();
};

std::vector<TestCase>& testCases();
int& failureCount();
int& checkCount();

struct Registrar {
    Registrar(const char* name, void (*fn)());
};

void reportCheck(bool condition, const char* expression, const char* file, int line);

} // namespace opal_test

#define OPAL_TEST(name)                                                                          \
    static void opal_test_body_##name();                                                         \
    static ::opal_test::Registrar opal_test_registrar_##name(#name, &opal_test_body_##name);     \
    static void opal_test_body_##name()

#define OPAL_CHECK(condition)                                                                   \
    ::opal_test::reportCheck(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define OPAL_CHECK_EQ(actual, expected)                                                           \
    ::opal_test::reportCheck((actual) == (expected),                                             \
                             #actual " == " #expected, __FILE__, __LINE__)

#define OPAL_CHECK_NE(actual, expected)                                                          \
    ::opal_test::reportCheck((actual) != (expected),                                             \
                             #actual " != " #expected, __FILE__, __LINE__)

#define OPAL_CHECK_TRUE(condition)                                                               \
    ::opal_test::reportCheck(static_cast<bool>(condition), #condition " is true",               \
                            __FILE__, __LINE__)

#define OPAL_CHECK_FALSE(condition)                                                              \
    ::opal_test::reportCheck(!static_cast<bool>(condition), #condition " is false",            \
                            __FILE__, __LINE__)

#define OPAL_CHECK_OK(expr)                                                                      \
    do {                                                                                         \
        auto opal_check_result_ = (expr);                                                        \
        ::opal_test::reportCheck(opal_check_result_.ok(), #expr " is ok", __FILE__, __LINE__);   \
    } while (0)
