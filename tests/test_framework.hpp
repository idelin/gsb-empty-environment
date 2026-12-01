#pragma once

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace tspec_test {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const std::string& name, std::function<void()> fn) {
        registry().push_back({name, std::move(fn)});
    }
};

inline int runAll() {
    int failures = 0;
    for (const TestCase& test : registry()) {
        try {
            test.fn();
            std::printf("[ PASS ] %s\n", test.name.c_str());
        } catch (const std::exception& ex) {
            ++failures;
            std::printf("[ FAIL ] %s: %s\n", test.name.c_str(), ex.what());
        } catch (...) {
            ++failures;
            std::printf("[ FAIL ] %s: unknown exception\n",
                        test.name.c_str());
        }
    }
    std::printf("\n%zu tests, %d failure(s)\n",
                static_cast<std::size_t>(registry().size()), failures);
    return failures == 0 ? 0 : 1;
}

}  // namespace tspec_test

#define TSPEC_CONCAT_INNER(a, b) a##b
#define TSPEC_CONCAT(a, b) TSPEC_CONCAT_INNER(a, b)

#define TEST_CASE(name)                                                  \
    static void TSPEC_CONCAT(tspec_test_fn_, __LINE__)();                \
    static tspec_test::Registrar TSPEC_CONCAT(tspec_test_reg_, __LINE__)( \
        name, &TSPEC_CONCAT(tspec_test_fn_, __LINE__));                  \
    static void TSPEC_CONCAT(tspec_test_fn_, __LINE__)()

#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            throw std::runtime_error(std::string("CHECK failed: ") +     \
                                     #cond + " (" + __FILE__ + ":" +     \
                                     std::to_string(__LINE__) + ")");    \
        }                                                                \
    } while (0)

#define CHECK_CLOSE(actual, expected, eps)                               \
    do {                                                                 \
        const double actualValue = (actual);                             \
        const double expectedValue = (expected);                        \
        if (std::abs(actualValue - expectedValue) > (eps)) {             \
            throw std::runtime_error(                                    \
                std::string("CHECK_CLOSE failed: ") + #actual + "=" +    \
                std::to_string(actualValue) + " vs " + #expected + "=" + \
                std::to_string(expectedValue) + " (" + __FILE__ + ":" +  \
                std::to_string(__LINE__) + ")");                         \
        }                                                                \
    } while (0)

#define CHECK_THROWS(expr, exType)                                      \
    do {                                                                 \
        bool caught = false;                                             \
        try {                                                            \
            expr;                                                        \
        } catch (const exType&) {                                        \
            caught = true;                                               \
        }                                                                \
        if (!caught) {                                                   \
            throw std::runtime_error(                                    \
                std::string("CHECK_THROWS failed: ") + #expr + " (" +    \
                __FILE__ + ":" + std::to_string(__LINE__) + ")");        \
        }                                                                \
    } while (0)
