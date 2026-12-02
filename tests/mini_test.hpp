// Minimal dependency-free unit test framework used by the GSB PKINIT tests.
#pragma once

#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace gsb::pkinit::test {

struct TestFailure : std::exception {
    explicit TestFailure(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }
    std::string message_;
};

struct TestCase {
    const char* name;
    std::function<void()> function;
};

inline std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> registry;
    return registry;
}

inline void registerTest(const char* name, std::function<void()> function) {
    testRegistry().push_back(TestCase{name, std::move(function)});
}

struct TestRegistrar {
    TestRegistrar(const char* name, void (*function)()) {
        registerTest(name, [function]() { function(); });
    }
};

template <typename T,
          typename std::enable_if<std::is_enum<T>::value, int>::type = 0>
std::string stringifyValue(const T& value) {
    return std::to_string(
        static_cast<long long>(static_cast<typename std::underlying_type<T>::type>(value)));
}

template <typename T,
          typename std::enable_if<!std::is_enum<T>::value, int>::type = 0>
std::string stringifyValue(const T& value) {
    std::ostringstream out;
    out << value;
    return out.str();
}

}  // namespace gsb::pkinit::test

#define GSB_TEST(name)                                                                 \
    static void gsb_test_##name();                                                     \
    static ::gsb::pkinit::test::TestRegistrar gsb_registrar_##name(#name,              \
                                                                   gsb_test_##name);   \
    static void gsb_test_##name()

#define GSB_CHECK(condition)                                                           \
    do {                                                                               \
        if (!(condition)) {                                                           \
            throw ::gsb::pkinit::test::TestFailure(                                   \
                std::string(__FILE__) + ":" + std::to_string(__LINE__) +              \
                ": CHECK failed: " #condition);                                        \
        }                                                                              \
    } while (0)

#define GSB_CHECK_EQ(actual, expected)                                                  \
    do {                                                                               \
        auto gsb_actual_ = (actual);                                                   \
        auto gsb_expected_ = (expected);                                              \
        if (!(gsb_actual_ == gsb_expected_)) {                                        \
            throw ::gsb::pkinit::test::TestFailure(                                   \
                std::string(__FILE__) + ":" + std::to_string(__LINE__) +              \
                ": CHECK_EQ failed: " #actual " == " #expected " (actual=" +           \
                ::gsb::pkinit::test::stringifyValue(gsb_actual_) +                    \
                ", expected=" +                                                        \
                ::gsb::pkinit::test::stringifyValue(gsb_expected_) + ")");            \
        }                                                                              \
    } while (0)

#define GSB_CHECK_NE(actual, expected)                                                 \
    do {                                                                               \
        auto gsb_actual_ = (actual);                                                   \
        auto gsb_expected_ = (expected);                                              \
        if (gsb_actual_ == gsb_expected_) {                                           \
            throw ::gsb::pkinit::test::TestFailure(                                   \
                std::string(__FILE__) + ":" + std::to_string(__LINE__) +              \
                ": CHECK_NE failed: " #actual " != " #expected);                      \
        }                                                                              \
    } while (0)

#define GSB_CHECK_THROWS(expression)                                                    \
    do {                                                                               \
        bool gsb_threw_ = false;                                                       \
        try {                                                                          \
            (void)(expression);                                                        \
        } catch (...) {                                                                \
            gsb_threw_ = true;                                                         \
        }                                                                              \
        if (!gsb_threw_) {                                                            \
            throw ::gsb::pkinit::test::TestFailure(                                   \
                std::string(__FILE__) + ":" + std::to_string(__LINE__) +              \
                ": expected exception from: " #expression);                           \
        }                                                                              \
    } while (0)
