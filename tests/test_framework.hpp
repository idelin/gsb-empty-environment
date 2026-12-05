#pragma once

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <vector>

#include "mioty/common.hpp"

namespace mioty_test {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

std::vector<TestCase>& cases();

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        cases().push_back(TestCase{name, std::move(fn)});
    }
};

inline int runAll(int argc, char** argv) {
    const char* filter = (argc > 1) ? argv[1] : nullptr;
    int passed = 0;
    int failed = 0;
    for (const TestCase& test : cases()) {
        if (filter != nullptr && test.name.find(filter) == std::string::npos) continue;
        std::printf("[ RUN  ] %s\n", test.name.c_str());
        try {
            test.fn();
            ++passed;
            std::printf("[  OK  ] %s\n", test.name.c_str());
        } catch (const std::exception& ex) {
            ++failed;
            std::printf("[ FAIL ] %s: %s\n", test.name.c_str(), ex.what());
        }
    }
    std::printf("\n%d passed, %d failed", passed, failed);
    if (filter != nullptr) std::printf(" (filter: %s)", filter);
    std::printf("\n");
    return failed == 0 ? 0 : 1;
}

class CheckFailure : public std::runtime_error {
public:
    CheckFailure(const char* file, int line, const std::string& expr)
        : std::runtime_error(std::string(file) + ":" + std::to_string(line) +
                             " check failed: " + expr) {}
};

inline void checkBytesEqual(const mioty::Bytes& actual,
                            std::initializer_list<std::uint8_t> expected,
                            const char* file, int line) {
    mioty::Bytes expectedBytes(expected);
    if (actual != expectedBytes) {
        throw CheckFailure(file, line, "byte sequences differ");
    }
}

} // namespace mioty_test

#define MIOTY_CHECK(cond)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            throw mioty_test::CheckFailure(__FILE__, __LINE__, #cond);                             \
        }                                                                                          \
    } while (0)

#define MIOTY_CHECK_EQ(a, b)                                                                       \
    do {                                                                                           \
        auto mioty_check_lhs = (a);                                                                \
        auto mioty_check_rhs = (b);                                                                \
        if (!(mioty_check_lhs == mioty_check_rhs)) {                                               \
            throw mioty_test::CheckFailure(__FILE__, __LINE__,                                     \
                                           std::string(#a " == " #b " (") +                       \
                                               std::to_string(mioty_check_lhs) + " vs " +         \
                                               std::to_string(mioty_check_rhs) + ")");             \
        }                                                                                          \
    } while (0)

#define MIOTY_CHECK_BYTES_EQ(actual, ...)                                                         \
    ::mioty_test::checkBytesEqual((actual), {__VA_ARGS__}, __FILE__, __LINE__)

#define MIOTY_TEST_CASE(name)                                                                      \
    static void mioty_test_fn_##name();                                                            \
    static mioty_test::Registrar mioty_test_reg_##name(#name, &mioty_test_fn_##name);             \
    static void mioty_test_fn_##name()
