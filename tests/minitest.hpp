#pragma once

#include <cstdio>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace mt {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        registry().push_back(TestCase{name, [fn]() { fn(); }});
    }
};

struct TestFailure : std::exception {
    std::string message;
    explicit TestFailure(std::string msg) : message(std::move(msg)) {}
    const char* what() const noexcept override { return message.c_str(); }
};

inline int runAll() {
    int failures = 0;
    for (const TestCase& test : registry()) {
        try {
            test.fn();
            std::printf("  PASS  %s\n", test.name.c_str());
        } catch (const TestFailure& failure) {
            ++failures;
            std::printf("  FAIL  %s: %s\n", test.name.c_str(),
                        failure.what());
        } catch (const std::exception& ex) {
            ++failures;
            std::printf("  ERROR %s: uncaught exception: %s\n",
                        test.name.c_str(), ex.what());
        } catch (...) {
            ++failures;
            std::printf("  ERROR %s: unknown exception\n",
                        test.name.c_str());
        }
    }
    std::printf("\n%d test(s), %d failure(s)\n",
                static_cast<int>(registry().size()), failures);
    return failures == 0 ? 0 : 1;
}

}  // namespace mt

#define SZG_CONCAT_INNER(a, b) a##b
#define SZG_CONCAT(a, b) SZG_CONCAT_INNER(a, b)

#define TEST_CASE(name)                                                     \
    static void name();                                                     \
    static mt::Registrar SZG_CONCAT(registrar_, name)(#name, name);        \
    static void name()

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            std::ostringstream szg_os_;                                     \
            szg_os_ << "CHECK failed: " #cond " at " << __FILE__ << ":"      \
                    << __LINE__;                                            \
            throw mt::TestFailure(szg_os_.str());                           \
        }                                                                   \
    } while (0)

#define CHECK_EQ(actual, expected)                                          \
    do {                                                                    \
        auto szg_actual_ = (actual);                                        \
        auto szg_expected_ = (expected);                                    \
        if (!(szg_actual_ == szg_expected_)) {                              \
            std::ostringstream szg_os_;                                     \
            szg_os_ << "CHECK_EQ failed: " #actual " == " #expected " (";   \
            szg_os_ << szg_actual_ << " vs " << szg_expected_ << ") at "    \
                    << __FILE__ << ":" << __LINE__;                          \
            throw mt::TestFailure(szg_os_.str());                           \
        }                                                                   \
    } while (0)

#define CHECK_TRUE(cond) CHECK(cond)
#define CHECK_FALSE(cond) CHECK(!(cond))
