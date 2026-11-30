#pragma once

#include <iostream>

namespace test {

inline int checks = 0;
inline int failures = 0;

inline void check(bool condition,
                  const char* expression,
                  const char* file,
                  int line) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << file << ':' << line << ": check failed: " << expression
                  << '\n';
    }
}

} // namespace test

#define CHECK(expression) \
    ::test::check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected) \
    ::test::check((actual) == (expected), #actual " == " #expected, __FILE__, __LINE__)
