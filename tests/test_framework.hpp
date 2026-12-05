#ifndef SOMEIPSEC_TEST_FRAMEWORK_HPP
#define SOMEIPSEC_TEST_FRAMEWORK_HPP

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "someipsec/types.hpp"

namespace someipsec_test {

struct TestCase {
    std::string name;
    std::function<void()> function;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

inline int registerCase(const char* name, std::function<void()> function) {
    registry().push_back(TestCase{name, std::move(function)});
    return 0;
}

inline int runAll(const char* suiteName) {
    int failures = 0;
    std::printf("== %s: %zu tests ==\n", suiteName, registry().size());
    for (const TestCase& test : registry()) {
        try {
            test.function();
            std::printf("[PASS] %s\n", test.name.c_str());
        } catch (const std::exception& exception) {
            ++failures;
            std::printf("[FAIL] %s: %s\n", test.name.c_str(),
                        exception.what());
        } catch (...) {
            ++failures;
            std::printf("[FAIL] %s: unknown exception\n", test.name.c_str());
        }
    }
    std::printf("== %s: %d failure(s) ==\n", suiteName, failures);
    return failures;
}

struct AssertionFailure : std::runtime_error {
    explicit AssertionFailure(const std::string& message)
        : std::runtime_error(message) {}
};

#define TEST_CASE(name)                                                      \
    static void name##_body();                                               \
    static const int name##_registered =                                     \
        ::someipsec_test::registerCase(#name, &name##_body);                 \
    static void name##_body()

#define REQUIRE(condition)                                                   \
    do {                                                                     \
        if (!(condition)) {                                                  \
            throw ::someipsec_test::AssertionFailure(                       \
                std::string("REQUIRE failed: ") + #condition + " (" +       \
                __FILE__ + ":" + std::to_string(__LINE__) + ")");            \
        }                                                                    \
    } while (0)

#define REQUIRE_ERROR(result, expected)                                      \
    do {                                                                     \
        auto&& r = (result);                                                 \
        if (r.ok() || r.error() != (expected)) {                             \
            throw ::someipsec_test::AssertionFailure(                       \
                std::string("REQUIRE_ERROR failed: expected ") +             \
                someipsec::toString(expected) + " got " +                    \
                someipsec::toString(r.ok() ? someipsec::SecError::Ok         \
                                           : r.error()) +                    \
                " (" + __FILE__ + ":" + std::to_string(__LINE__) + ")");     \
        }                                                                    \
    } while (0)

}  // namespace someipsec_test

#endif
