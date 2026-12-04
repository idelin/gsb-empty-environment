// Minimal self-contained unit-test framework (C++17, standard library only).
// It provides TEST_CASE, CHECK/CHECK_EQ style assertions and a main runner
// registered through CTest.  No third-party test framework is required.

#pragma once

#include <cstdlib>
#include <exception>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace psttest {

struct TestCase {
    std::string name;
    std::function<void()> function;
};

inline std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> registry;
    return registry;
}

struct TestRegistrar {
    TestRegistrar(const char* name, std::function<void()> function) {
        testRegistry().push_back(TestCase{name, std::move(function)});
    }
};

class AssertionFailure : public std::runtime_error {
public:
    AssertionFailure(const std::string& message, const char* file, int line)
        : std::runtime_error(message), file_(file), line_(line) {}

    const char* file() const { return file_; }
    int line() const { return line_; }

private:
    const char* file_;
    int line_;
};

inline void failAssertion(const std::string& expression, const char* file,
                           int line) {
    throw AssertionFailure("assertion failed: " + expression, file, line);
}

template <typename A, typename B>
std::string describeComparison(const A& a, const B& b) {
    std::ostringstream out;
    out << a << " != " << b;
    return out.str();
}

inline int runAllTests(int argc, char** argv) {
    std::string filter;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--list") {
            for (const TestCase& test : testRegistry()) {
                std::cout << test.name << '\n';
            }
            return 0;
        }
        if (!arg.empty() && arg[0] != '-') {
            filter = arg;
        }
    }

    std::size_t passed = 0;
    std::size_t failed = 0;
    for (const TestCase& test : testRegistry()) {
        if (!filter.empty() && test.name.find(filter) == std::string::npos) {
            continue;
        }
        try {
            test.function();
            std::cout << "[PASS] " << test.name << '\n';
            ++passed;
        } catch (const AssertionFailure& ex) {
            std::cout << "[FAIL] " << test.name << " (" << ex.file() << ':'
                      << ex.line() << ") " << ex.what() << '\n';
            ++failed;
        } catch (const std::exception& ex) {
            std::cout << "[FAIL] " << test.name << " (unexpected exception) "
                      << ex.what() << '\n';
            ++failed;
        } catch (...) {
            std::cout << "[FAIL] " << test.name << " (unknown exception)\n";
            ++failed;
        }
    }

    std::cout << "\n" << passed << " test(s) passed, " << failed
              << " failed\n";
    return failed == 0 ? 0 : 1;
}

}  // namespace psttest

#define PST_TEST_CONCAT_IMPL(a, b) a##b
#define PST_TEST_CONCAT(a, b) PST_TEST_CONCAT_IMPL(a, b)

#define TEST_CASE(name)                                                        \
    static void PST_TEST_CONCAT(pst_test_body_, name)();                       \
    static ::psttest::TestRegistrar PST_TEST_CONCAT(pst_test_reg_, name)(       \
        #name, &PST_TEST_CONCAT(pst_test_body_, name));                       \
    static void PST_TEST_CONCAT(pst_test_body_, name)()

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            ::psttest::failAssertion(#condition, __FILE__, __LINE__);          \
        }                                                                      \
    } while (0)

#define CHECK_TRUE(condition) CHECK(condition)

#define CHECK_FALSE(condition) CHECK(!(condition))

#define CHECK_EQ(actual, expected)                                             \
    do {                                                                       \
        auto pst_actual_ = (actual);                                           \
        auto pst_expected_ = (expected);                                       \
        if (!(pst_actual_ == pst_expected_)) {                                 \
            std::ostringstream pst_out_;                                       \
            pst_out_ << #actual " == " #expected " : " << pst_actual_          \
                     << " != " << pst_expected_;                               \
            throw ::psttest::AssertionFailure(pst_out_.str(), __FILE__,        \
                                              __LINE__);                       \
        }                                                                      \
    } while (0)

#define CHECK_NE(actual, expected)                                             \
    do {                                                                       \
        auto pst_actual_ = (actual);                                           \
        auto pst_expected_ = (expected);                                       \
        if (pst_actual_ == pst_expected_) {                                    \
            std::ostringstream pst_out_;                                       \
            pst_out_ << #actual " != " #expected " : both equal "              \
                     << pst_actual_;                                           \
            throw ::psttest::AssertionFailure(pst_out_.str(), __FILE__,        \
                                              __LINE__);                       \
        }                                                                      \
    } while (0)

#define CHECK_GE(actual, bound)                                                \
    do {                                                                       \
        auto pst_actual_ = (actual);                                           \
        auto pst_bound_ = (bound);                                             \
        if (pst_actual_ < pst_bound_) {                                        \
            std::ostringstream pst_out_;                                       \
            pst_out_ << #actual " >= " #bound " : " << pst_actual_             \
                     << " < " << pst_bound_;                                  \
            throw ::psttest::AssertionFailure(pst_out_.str(), __FILE__,        \
                                              __LINE__);                       \
        }                                                                      \
    } while (0)

#define CHECK_GT(actual, bound)                                                \
    do {                                                                       \
        auto pst_actual_ = (actual);                                           \
        auto pst_bound_ = (bound);                                             \
        if (!(pst_actual_ > pst_bound_)) {                                     \
            std::ostringstream pst_out_;                                       \
            pst_out_ << #actual " > " #bound " : " << pst_actual_              \
                     << " <= " << pst_bound_;                                  \
            throw ::psttest::AssertionFailure(pst_out_.str(), __FILE__,        \
                                              __LINE__);                       \
        }                                                                      \
    } while (0)

#define CHECK_LE(actual, bound)                                                \
    do {                                                                       \
        auto pst_actual_ = (actual);                                           \
        auto pst_bound_ = (bound);                                             \
        if (pst_actual_ > pst_bound_) {                                        \
            std::ostringstream pst_out_;                                       \
            pst_out_ << #actual " <= " #bound " : " << pst_actual_             \
                     << " > " << pst_bound_;                                   \
            throw ::psttest::AssertionFailure(pst_out_.str(), __FILE__,        \
                                              __LINE__);                       \
        }                                                                      \
    } while (0)
