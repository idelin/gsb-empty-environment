// Tiny dependency-free test registry used by the iso9660_scan unit tests.

#pragma once

#include <exception>
#include <functional>
#include <string>
#include <vector>

namespace testfw {

struct TestCase {
    std::string name;
    std::function<void()> function;
};

inline std::vector<TestCase>& test_registry() {
    static std::vector<TestCase> registry;
    return registry;
}

inline int register_test(const std::string& name, std::function<void()> function) {
    test_registry().push_back(TestCase{name, std::move(function)});
    return 0;
}

class TestFailure : public std::runtime_error {
public:
    explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

}  // namespace testfw

#define TEST_CASE(name)                                                                  \
    static void test_case_##name();                                                     \
    static const int test_registration_##name =                                         \
        ::testfw::register_test(#name, &test_case_##name);                              \
    static void test_case_##name()

#define CHECK(condition)                                                                 \
    do {                                                                                 \
        if (!(condition)) {                                                              \
            throw ::testfw::TestFailure(std::string("CHECK failed: ") + #condition +     \
                                        " at " + __FILE__ + ":" + std::to_string(__LINE__)); \
        }                                                                                \
    } while (false)

#define CHECK_EQ(actual, expected)                                                       \
    do {                                                                                 \
        auto check_actual = (actual);                                                    \
        auto check_expected = (expected);                                                \
        if (!(check_actual == check_expected)) {                                         \
            throw ::testfw::TestFailure(std::string("CHECK_EQ failed: ") + #actual +     \
                                        " == " + #expected + " at " + __FILE__ + ":" +    \
                                        std::to_string(__LINE__));                       \
        }                                                                                \
    } while (false)
