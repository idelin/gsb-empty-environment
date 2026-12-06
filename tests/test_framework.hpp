#pragma once

#include <exception>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace rail50159_test {

struct TestCase {
    std::string name;
    std::function<void()> function;
};

inline std::vector<TestCase>& testCases() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> function) {
        testCases().push_back(TestCase{name, std::move(function)});
    }
};

class TestFailure : public std::runtime_error {
public:
    explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

inline void failAt(const char* file, int line, const std::string& message) {
    std::ostringstream output;
    output << file << ':' << line << " " << message;
    throw TestFailure(output.str());
}

template <typename Left, typename Right>
inline void checkEqual(const char* file, int line, const char* expression,
                       const Left& left, const Right& right) {
    if (!(left == right)) {
        failAt(file, line, std::string("CHECK_EQ failed: ") + expression);
    }
}

}  // namespace rail50159_test

#define R50159_TEST(name)                                                                          \
    static void r50159_test_function_##name();                                                     \
    static ::rail50159_test::Registrar r50159_test_registrar_##name(                              \
        #name, &r50159_test_function_##name);                                                     \
    static void r50159_test_function_##name()

#define R50159_CHECK(condition)                                                                    \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            ::rail50159_test::failAt(__FILE__, __LINE__,                                           \
                                     std::string("CHECK failed: ") + #condition);                  \
        }                                                                                          \
    } while (false)

#define R50159_CHECK_EQ(left, right)                                                               \
    ::rail50159_test::checkEqual(__FILE__, __LINE__, #left " == " #right, (left), (right))
