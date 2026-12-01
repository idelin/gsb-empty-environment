#pragma once

#include <exception>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace aries_test {

struct TestCase {
    std::string suite;
    std::string name;
    void (*fn)();
};

std::vector<TestCase>& testRegistry();
int registerTestCase(const std::string& suite, const std::string& name,
                     void (*fn)());

class TestAssertion : public std::runtime_error {
public:
    TestAssertion(const std::string& message) : std::runtime_error(message) {}
};

[[noreturn]] void failAssertion(const std::string& expression,
                                 const char* file, int line);

inline bool shouldRunSuite(const std::string& suite, int argc, char** argv,
                           std::string* filter_error) {
    std::string only;
    std::string exclude;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        const std::string prefix_only = "--suite=";
        const std::string prefix_excl = "--exclude-suite=";
        if (arg.rfind(prefix_only, 0) == 0) {
            only = arg.substr(prefix_only.size());
        } else if (arg.rfind(prefix_excl, 0) == 0) {
            exclude = arg.substr(prefix_excl.size());
        } else if (arg == "--list") {
            for (const TestCase& tc : testRegistry()) {
                std::cout << tc.suite << "/" << tc.name << '\n';
            }
            std::exit(0);
        } else {
            if (filter_error != nullptr) {
                *filter_error = "unknown argument: " + arg;
            }
            return false;
        }
    }
    if (!only.empty() && only != suite) return false;
    if (!exclude.empty() && exclude == suite) return false;
    return true;
}

}  // namespace aries_test

#define ARIES_TEST_CAT_IMPL(a, b) a##b
#define ARIES_TEST_CAT(a, b) ARIES_TEST_CAT_IMPL(a, b)

#define TEST_CASE(suite, name)                                                 \
    static void ARIES_TEST_CAT(aries_test_fn_, __LINE__)();                    \
    namespace {                                                                 \
    struct ARIES_TEST_CAT(AriesTestRegistrar_, __LINE__) {                      \
        ARIES_TEST_CAT(AriesTestRegistrar_, __LINE__)() {                      \
            ::aries_test::registerTestCase(                                     \
                suite, name, &ARIES_TEST_CAT(aries_test_fn_, __LINE__));       \
        }                                                                       \
    } ARIES_TEST_CAT(aries_test_registrar_, __LINE__);                          \
    }                                                                           \
    static void ARIES_TEST_CAT(aries_test_fn_, __LINE__)()

#define REQUIRE(condition)                                                     \
    do {                                                                        \
        if (!(condition)) {                                                    \
            ::aries_test::failAssertion(#condition, __FILE__, __LINE__);       \
        }                                                                       \
    } while (0)

#define REQUIRE_EQ(actual, expected)                                           \
    do {                                                                        \
        auto aries_require_actual_ = (actual);                                 \
        auto aries_require_expected_ = (expected);                               \
        if (!(aries_require_actual_ == aries_require_expected_)) {               \
            std::ostringstream aries_require_os_;                               \
            aries_require_os_ << "REQUIRE_EQ(" #actual ", " #expected          \
                              << ") failed: " << aries_require_actual_         \
                              << " != " << aries_require_expected_;             \
            ::aries_test::failAssertion(aries_require_os_.str(), __FILE__,    \
                                        __LINE__);                              \
        }                                                                       \
    } while (0)

#define REQUIRE_THROWS(expression, exception_type)                             \
    do {                                                                        \
        bool aries_require_threw_ = false;                                     \
        try {                                                                   \
            (void)(expression);                                                 \
        } catch (const exception_type&) {                                       \
            aries_require_threw_ = true;                                        \
        } catch (...) {                                                         \
            ::aries_test::failAssertion(                                       \
                "REQUIRE_THROWS(" #expression ") threw a different exception", \
                __FILE__, __LINE__);                                            \
        }                                                                       \
        if (!aries_require_threw_) {                                            \
            ::aries_test::failAssertion(                                       \
                "REQUIRE_THROWS(" #expression ") did not throw", __FILE__,      \
                __LINE__);                                                      \
        }                                                                       \
    } while (0)
