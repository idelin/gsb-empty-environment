// Minimal zero-dependency test registry/assertion framework for the
// knx_firewall test suite (C++17 standard library only).

#pragma once

#include <cstdio>
#include <exception>
#include <string>
#include <vector>

namespace knxtest {

struct TestCase {
    const char* name;
    void (*function)();
};

std::vector<TestCase>& testRegistry();

struct TestRegistrar {
    TestRegistrar(const char* name, void (*function)());
};

class TestFailure : public std::runtime_error {
public:
    explicit TestFailure(const std::string& message)
        : std::runtime_error(message) {}
};

void checkTrue(bool condition, const char* expression, const char* file,
               int line);

}  // namespace knxtest

#define KNX_TEST_CONCAT_IMPL(a, b) a##b
#define KNX_TEST_CONCAT(a, b) KNX_TEST_CONCAT_IMPL(a, b)

#define KNX_TEST(name)                                                        \
    static void knx_test_function_##name();                                    \
    static ::knxtest::TestRegistrar KNX_TEST_CONCAT(knx_test_registrar_, name)( \
        #name, &knx_test_function_##name);                                    \
    static void knx_test_function_##name()

#define CHECK(condition)                                                       \
    ::knxtest::checkTrue(static_cast<bool>(condition), #condition,            \
                         __FILE__, __LINE__)

#define CHECK_EQ(actual, expected)                                             \
    do {                                                                       \
        auto knx_check_actual_ = (actual);                                    \
        auto knx_check_expected_ = (expected);                                \
        if (!(knx_check_actual_ == knx_check_expected_)) {                     \
            std::fprintf(stderr,                                                \
                         "CHECK_EQ failed at %s:%d: %s == %s\n", __FILE__,     \
                         __LINE__, #actual, #expected);                        \
            throw ::knxtest::TestFailure("CHECK_EQ failed");                    \
        }                                                                      \
    } while (0)

#define CHECK_NE(actual, expected)                                             \
    do {                                                                       \
        auto knx_check_actual_ = (actual);                                    \
        auto knx_check_expected_ = (expected);                                \
        if (knx_check_actual_ == knx_check_expected_) {                        \
            std::fprintf(stderr,                                                \
                         "CHECK_NE failed at %s:%d: %s != %s\n", __FILE__,     \
                         __LINE__, #actual, #expected);                        \
            throw ::knxtest::TestFailure("CHECK_NE failed");                    \
        }                                                                      \
    } while (0)
