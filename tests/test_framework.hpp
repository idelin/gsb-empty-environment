// Minimal standard-library-only test harness for arc::secure_shield.
#ifndef ARC_SECURE_SHIELD_TEST_FRAMEWORK_HPP
#define ARC_SECURE_SHIELD_TEST_FRAMEWORK_HPP

#include <cstdio>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace arc_test {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

std::vector<TestCase>& registry();
int& failureCount();
int& checkCount();

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        registry().push_back(TestCase{name, std::move(fn)});
    }
};

inline void reportFailure(const char* file, int line, const std::string& message) {
    ++failureCount();
    std::cerr << "  FAIL " << file << ':' << line << " - " << message << '\n';
}

template <typename T>
std::string stringify(const T& value) {
    std::ostringstream out;
    if constexpr (std::is_enum<T>::value) {
        out << static_cast<long long>(
            static_cast<typename std::underlying_type<T>::type>(value));
    } else {
        out << value;
    }
    return out.str();
}

template <typename A, typename B>
void checkEqual(const A& actual, const B& expected, const char* expr_a,
                const char* expr_b, const char* file, int line) {
    ++checkCount();
    if (!(actual == expected)) {
        std::ostringstream msg;
        msg << "CHECK_EQ(" << expr_a << ", " << expr_b << ") failed: actual="
            << stringify(actual) << " expected=" << stringify(expected);
        reportFailure(file, line, msg.str());
    }
}

inline void checkTrue(bool condition, const char* expression, const char* file, int line,
                     const std::string& extra = {}) {
    ++checkCount();
    if (!condition) {
        reportFailure(file, line,
                      std::string("CHECK(") + expression + ") failed" +
                          (extra.empty() ? "" : (": " + extra)));
    }
}

int runAll();

} // namespace arc_test

#define ARC_TEST_CONCAT_INNER(a, b) a##b
#define ARC_TEST_CONCAT(a, b) ARC_TEST_CONCAT_INNER(a, b)

#define TEST_CASE(name)                                                                          \
    static void name();                                                                          \
    static ::arc_test::Registrar ARC_TEST_CONCAT(arc_test_registrar_, __LINE__)(#name, name);   \
    static void name()

#define CHECK(cond) ::arc_test::checkTrue((cond), #cond, __FILE__, __LINE__)
#define CHECK_MSG(cond, msg) ::arc_test::checkTrue((cond), #cond, __FILE__, __LINE__, (msg))
#define CHECK_EQ(actual, expected)                                                               \
    ::arc_test::checkEqual((actual), (expected), #actual, #expected, __FILE__, __LINE__)

#endif // ARC_SECURE_SHIELD_TEST_FRAMEWORK_HPP
