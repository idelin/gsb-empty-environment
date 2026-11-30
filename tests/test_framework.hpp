#ifndef EBPF_VERIFY_TEST_FRAMEWORK_HPP
#define EBPF_VERIFY_TEST_FRAMEWORK_HPP

#include <cstdlib>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "ebpf_verify/verifier.hpp"

namespace test_framework {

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
            std::cout << "[ PASS ] " << test.name << '\n';
        } catch (const std::exception& ex) {
            ++failures;
            std::cout << "[ FAIL ] " << test.name << ": " << ex.what()
                      << '\n';
        }
    }
    const auto total = static_cast<int>(registry().size());
    std::cout << total - failures << '/' << total
              << " tests passed\n";
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

[[noreturn]] inline void fail(const std::string& message) {
    throw std::runtime_error(message);
}

}  // namespace test_framework

#define TEST_CASE(name)                                                    \
    static void name();                                                    \
    static ::test_framework::Registrar registrar_##name(#name, name);      \
    static void name()

#define CHECK(condition)                                                  \
    do {                                                                  \
        if (!(condition)) {                                               \
            ::test_framework::fail(std::string("CHECK failed: ") +       \
                                   #condition + " at " + __FILE__ + ":" + \
                                   std::to_string(__LINE__));             \
        }                                                                 \
    } while (false)

#define CHECK_OK(result)                                                  \
    do {                                                                  \
        const auto& r = (result);                                         \
        if (!r.ok()) {                                                    \
            ::test_framework::fail(std::string("expected success: ") +    \
                                   r.to_string());                        \
        }                                                                 \
    } while (false)

#define CHECK_ERROR(result, code)                                         \
    do {                                                                  \
        const auto& r = (result);                                         \
        if (!r.contains(code)) {                                          \
            ::test_framework::fail(std::string("missing error ") +        \
                                   ebpf_verify::error_code_name(code) +   \
                                   ", got: " + r.to_string());            \
        }                                                                 \
    } while (false)

#endif  // EBPF_VERIFY_TEST_FRAMEWORK_HPP
