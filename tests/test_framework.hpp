// tests/test_framework.hpp - Minimal self-contained unit test framework
// (no third-party dependencies).
#pragma once

#include <cstdio>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace eigrpsec_test {

struct TestCase {
    std::string name;
    std::function<void()> function;
};

inline std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> registry;
    return registry;
}

inline int g_checkCount = 0;
inline int g_failureCount = 0;

inline void reportCheck(bool condition, const std::string& expression,
                        const char* file, int line) {
    ++g_checkCount;
    if (!condition) {
        ++g_failureCount;
        std::fprintf(stderr, "  CHECK FAILED %s:%d: %s\n", file, line, expression.c_str());
    }
}

template <typename Actual, typename Expected>
inline void reportEqual(const Actual& actual, const Expected& expected,
                        const std::string& expression, const char* file, int line) {
    ++g_checkCount;
    if (!(actual == expected)) {
        ++g_failureCount;
        std::ostringstream stream;
        stream << expression << " (values differ)";
        std::fprintf(stderr, "  CHECK_EQ FAILED %s:%d: %s\n", file, line,
                     stream.str().c_str());
    }
}

} // namespace eigrpsec_test

#define EIGRP_TEST_CASE(name)                                                                 \
    static void eigrp_test_body_##name();                                                     \
    namespace {                                                                               \
    struct EigrpTestRegistrar_##name {                                                        \
        EigrpTestRegistrar_##name() {                                                         \
            ::eigrpsec_test::testRegistry().push_back(                                        \
                {#name, &eigrp_test_body_##name});                                            \
        }                                                                                     \
    } eigrp_test_registrar_instance_##name;                                                   \
    }                                                                                         \
    static void eigrp_test_body_##name()

#define CHECK(condition)                                                                      \
    ::eigrpsec_test::reportCheck(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected)                                                            \
    ::eigrpsec_test::reportEqual((actual), (expected),                                        \
                                 std::string(#actual) + " == " + #expected, __FILE__, __LINE__)

#define CHECK_NE(actual, expected)                                                           \
    ::eigrpsec_test::reportCheck(((actual) != (expected)),                                    \
                                std::string(#actual) + " != " + #expected,                    \
                                __FILE__, __LINE__)
