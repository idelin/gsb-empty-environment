#pragma once

#include <cstdint>
#include <iostream>
#include <string>

#include "dmrpsync/common.hpp"

namespace dmrtest {

inline int g_checks = 0;
inline int g_failures = 0;

inline void checkTrue(bool condition, const char* expression,
                      const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "  FAIL " << file << ':' << line
                  << ": assertion failed: " << expression << '\n';
    }
}

template <class T>
void printValue(std::ostream& out, const T& value) {
    out << value;
}

inline void printValue(std::ostream& out, uint8_t value) {
    out << static_cast<unsigned>(value);
}

inline void printValue(std::ostream& out, int8_t value) {
    out << static_cast<unsigned>(static_cast<uint8_t>(value));
}

template <class A, class B>
void checkEq(const A& actual, const B& expected, const char* actualExpr,
             const char* expectedExpr, const char* file, int line) {
    ++g_checks;
    if (!(actual == expected)) {
        ++g_failures;
        std::cerr << "  FAIL " << file << ':' << line << ": "
                  << actualExpr << " != " << expectedExpr << " (actual=";
        printValue(std::cerr, actual);
        std::cerr << ", expected=";
        printValue(std::cerr, expected);
        std::cerr << ")\n";
    }
}

inline void checkStatus(const dmrpsync::Status& status,
                        const char* expression, const char* file, int line) {
    ++g_checks;
    if (!status.ok()) {
        ++g_failures;
        std::cerr << "  FAIL " << file << ':' << line << ": " << expression
                  << " returned " << dmrpsync::errorName(status.code)
                  << " (" << status.detail << ")\n";
    }
}

inline void checkError(const dmrpsync::Status& status,
                       dmrpsync::Error expected, const char* expression,
                       const char* file, int line) {
    ++g_checks;
    if (status.code != expected) {
        ++g_failures;
        std::cerr << "  FAIL " << file << ':' << line << ": " << expression
                  << " expected " << dmrpsync::errorName(expected)
                  << " but got " << dmrpsync::errorName(status.code)
                  << " (" << status.detail << ")\n";
    }
}

} // namespace dmrtest

#define DMR_CHECK(cond) \
    ::dmrtest::checkTrue(static_cast<bool>(cond), #cond, __FILE__, __LINE__)

#define DMR_CHECK_EQ(actual, expected) \
    ::dmrtest::checkEq((actual), (expected), #actual, #expected, \
                       __FILE__, __LINE__)

#define DMR_CHECK_OK(status) \
    ::dmrtest::checkStatus((status), #status, __FILE__, __LINE__)

#define DMR_CHECK_ERR(status, code) \
    ::dmrtest::checkError((status), dmrpsync::Error::code, #status, \
                          __FILE__, __LINE__)

#define DMR_RUN(name)                                                          \
    do {                                                                       \
        std::cout << "[ RUN  ] " << #name << '\n';                             \
        name();                                                                \
        std::cout << "[ DONE ] " << #name << '\n';                             \
    } while (0)
