#pragma once

// Minimal dependency-free test framework: TEST_CASE registers a case into a
// global registry; test_main.cpp runs everything and returns a process code.

#include <exception>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace gsb_test {

class TestFailure : public std::exception {
public:
    explicit TestFailure(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

struct TestCase {
    std::string name;
    std::function<void()> run;
};

class TestRegistry {
public:
    static TestRegistry& instance() {
        static TestRegistry registry;
        return registry;
    }

    void add(std::string name, std::function<void()> run) {
        cases_.push_back(TestCase{std::move(name), std::move(run)});
    }

    int execute() {
        std::cout << "GSB security core test suite: " << cases_.size()
                  << " case(s)\n";
        std::size_t passed = 0;
        std::size_t failed = 0;
        for (const TestCase& test_case : cases_) {
            try {
                test_case.run();
                ++passed;
                std::cout << "[PASS] " << test_case.name << '\n';
            } catch (const TestFailure& failure) {
                ++failed;
                std::cout << "[FAIL] " << test_case.name << "\n"
                          << "       " << failure.what() << '\n';
            } catch (const std::exception& exception) {
                ++failed;
                std::cout << "[FAIL] " << test_case.name << "\n"
                          << "       unexpected exception: "
                          << exception.what() << '\n';
            } catch (...) {
                ++failed;
                std::cout << "[FAIL] " << test_case.name
                          << "\n       unknown exception\n";
            }
        }
        std::cout << "Summary: " << passed << " passed, " << failed
                  << " failed, " << cases_.size() << " total\n";
        return failed == 0 ? 0 : 1;
    }

private:
    std::vector<TestCase> cases_;
};

struct Registrar {
    Registrar(const char* name, std::function<void()> run) {
        TestRegistry::instance().add(name, std::move(run));
    }
};

} // namespace gsb_test

#define GSB_PP_CAT_IMPL(a, b) a##b
#define GSB_PP_CAT(a, b) GSB_PP_CAT_IMPL(a, b)

// Each invocation sits on its own source line so __LINE__ yields a stable
// unique suffix for the generated function and registrar object.
#define TEST_CASE(NAME)                                                                   \
    static void GSB_PP_CAT(gsb_case_, __LINE__)();                                        \
    static ::gsb_test::Registrar GSB_PP_CAT(gsb_registrar_, __LINE__)(                    \
        NAME, []() { GSB_PP_CAT(gsb_case_, __LINE__)(); });                              \
    static void GSB_PP_CAT(gsb_case_, __LINE__)()

#define GSB_CHECK(condition)                                                               \
    do {                                                                                   \
        if (!(condition)) {                                                                \
            std::ostringstream gsb_stream;                                                 \
            gsb_stream << "check failed: " #condition << " at " << __FILE__ << ':'         \
                       << __LINE__;                                                        \
            throw ::gsb_test::TestFailure(gsb_stream.str());                               \
        }                                                                                  \
    } while (0)

#define GSB_CHECK_EQ(actual, expected)                                                    \
    do {                                                                                   \
        auto gsb_actual = (actual);                                                        \
        auto gsb_expected = (expected);                                                   \
        if (!(gsb_actual == gsb_expected)) {                                               \
            std::ostringstream gsb_stream;                                                 \
            gsb_stream << "equality failed: " #actual " == " #expected " at "             \
                       << __FILE__ << ':' << __LINE__;                                     \
            throw ::gsb_test::TestFailure(gsb_stream.str());                               \
        }                                                                                  \
    } while (0)

#define GSB_CHECK_NE(actual, expected)                                                     \
    do {                                                                                   \
        auto gsb_actual = (actual);                                                        \
        auto gsb_expected = (expected);                                                   \
        if (gsb_actual == gsb_expected) {                                                  \
            std::ostringstream gsb_stream;                                                 \
            gsb_stream << "inequality failed: " #actual " != " #expected " at "           \
                       << __FILE__ << ':' << __LINE__;                                     \
            throw ::gsb_test::TestFailure(gsb_stream.str());                               \
        }                                                                                  \
    } while (0)
