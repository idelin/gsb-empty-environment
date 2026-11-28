// SPDX-License-Identifier: MIT
//
// Minimal zero-dependency unit-test framework (assertion based).

#ifndef DMVERITY_TEST_FRAMEWORK_HPP
#define DMVERITY_TEST_FRAMEWORK_HPP

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace dmverity {
namespace testing {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        registry().push_back(TestCase{name, std::move(fn)});
    }
};

inline int run_all() {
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
            std::printf("[ FAIL ] %s: unknown exception\n", test.name.c_str());
        }
    }
    std::printf("\n%zu tests, %d failure(s)\n", registry().size(), failures);
    return failures == 0 ? 0 : 1;
}

}  // namespace testing
}  // namespace dmverity

#define DMV_CONCAT_INNER(a, b) a##b
#define DMV_CONCAT(a, b) DMV_CONCAT_INNER(a, b)

#define TEST_CASE(name)                                                     \
    static void DMV_CONCAT(dmv_test_fn_, __LINE__)();                       \
    static ::dmverity::testing::Registrar DMV_CONCAT(dmv_test_reg_,        \
                                                     __LINE__)(             \
        name, &DMV_CONCAT(dmv_test_fn_, __LINE__));                         \
    static void DMV_CONCAT(dmv_test_fn_, __LINE__)()

#define CHECK(condition)                                                    \
    do {                                                                    \
        if (!(condition)) {                                                 \
            throw std::runtime_error(std::string("CHECK failed: ") +       \
                                     #condition + " at " + __FILE__ + ":" + \
                                     std::to_string(__LINE__));             \
        }                                                                   \
    } while (0)

#define CHECK_EQ(a, b)                                                      \
    do {                                                                    \
        if (!((a) == (b))) {                                                \
            throw std::runtime_error(std::string("CHECK_EQ failed: ") +     \
                                     #a " == " #b " at " + __FILE__ +       \
                                     ":" + std::to_string(__LINE__));       \
        }                                                                   \
    } while (0)

#endif  // DMVERITY_TEST_FRAMEWORK_HPP
