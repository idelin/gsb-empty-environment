#pragma once

#include <cstdint>
#include <exception>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace test {

using TestFn = void (*)();

struct TestCase {
    const char* name;
    TestFn fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, TestFn fn) {
        registry().push_back(TestCase{name, fn});
    }
};

inline void fail(const std::string& message, const char* file, int line) {
    std::ostringstream out;
    out << file << ':' << line << ": " << message;
    throw std::runtime_error(out.str());
}

template <typename T>
std::string to_text(const T& value) {
    if constexpr (std::is_enum<T>::value) {
        return std::to_string(static_cast<long long>(value));
    } else if constexpr (std::is_same<T, std::uint8_t>::value ||
                         std::is_same<T, std::int8_t>::value) {
        return std::to_string(static_cast<int>(value));
    } else {
        std::ostringstream out;
        out << value;
        return out.str();
    }
}

}  // namespace test

#define TEST_CASE(name)                                                   \
    static void name();                                                   \
    static ::test::Registrar registrar_##name(#name, &name);              \
    static void name()

#define CHECK(expression)                                                 \
    do {                                                                  \
        if (!(expression)) {                                              \
            ::test::fail("CHECK failed: " #expression, __FILE__,          \
                         __LINE__);                                       \
        }                                                                 \
    } while (false)

#define CHECK_EQ(actual, expected)                                        \
    do {                                                                  \
        const auto check_actual = (actual);                               \
        const auto check_expected = (expected);                           \
        if (!(check_actual == check_expected)) {                          \
            ::test::fail(std::string("CHECK_EQ failed: " #actual          \
                                     " == " #expected " (") +             \
                             ::test::to_text(check_actual) + " vs " +     \
                             ::test::to_text(check_expected) + ")",       \
                         __FILE__, __LINE__);                             \
        }                                                                 \
    } while (false)

#define CHECK_NE(actual, unexpected)                                      \
    do {                                                                  \
        const auto check_actual = (actual);                               \
        const auto check_unexpected = (unexpected);                       \
        if (check_actual == check_unexpected) {                           \
            ::test::fail(std::string("CHECK_NE failed: " #actual          \
                                     " != " #unexpected),                 \
                         __FILE__, __LINE__);                             \
        }                                                                 \
    } while (false)

#define CHECK_TRUE(expression) CHECK(expression)
