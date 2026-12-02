// Minimal assertion-based test framework; standard library only.
#ifndef LLDP_TEST_FRAMEWORK_HPP
#define LLDP_TEST_FRAMEWORK_HPP

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>
#include <vector>

namespace lldp_test {

struct TestCase {
    const char* name;
    void (*fn)();
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        registry().push_back(TestCase{name, fn});
    }
};

struct AssertionError : std::exception {
    std::string message;
    explicit AssertionError(std::string text) : message(std::move(text)) {}
    const char* what() const noexcept override { return message.c_str(); }
};

inline int run_all() {
    int failures = 0;
    for (const TestCase& test : registry()) {
        try {
            test.fn();
            std::printf("[PASS] %s\n", test.name);
        } catch (const std::exception& error) {
            std::printf("[FAIL] %s: %s\n", test.name, error.what());
            ++failures;
        } catch (...) {
            std::printf("[FAIL] %s: unknown exception\n", test.name);
            ++failures;
        }
    }
    std::printf("%zu tests, %d failure(s)\n", registry().size(), failures);
    return failures == 0 ? 0 : 1;
}

} // namespace lldp_test

#define TEST_CASE(name)                                                      \
    static void name();                                                      \
    static ::lldp_test::Registrar registrar_##name(#name, name);             \
    static void name()

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            throw ::lldp_test::AssertionError(                               \
                std::string("CHECK failed: ") + #condition + " (" +          \
                __FILE__ + ":" + std::to_string(__LINE__) + ")");            \
        }                                                                    \
    } while (0)

#define CHECK_EQ(actual, expected)                                           \
    do {                                                                     \
        auto actual_value = (actual);                                        \
        auto expected_value = (expected);                                    \
        if (!(actual_value == expected_value)) {                             \
            throw ::lldp_test::AssertionError(                               \
                std::string("CHECK_EQ failed: ") + #actual + " != " +        \
                #expected + " (" + __FILE__ + ":" +                          \
                std::to_string(__LINE__) + ")");                             \
        }                                                                    \
    } while (0)

#define RUN_TESTS() int main() { return ::lldp_test::run_all(); }

#endif // LLDP_TEST_FRAMEWORK_HPP
