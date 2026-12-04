#pragma once

#include <cstdio>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace ss_test {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& testCases() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        testCases().push_back(TestCase{name, std::move(fn)});
    }
};

class AssertionFailure : public std::exception {
public:
    explicit AssertionFailure(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }
private:
    std::string message_;
};

inline int runAll(int argc, char** argv) {
    std::string filter;
    if (argc >= 2) {
        filter = argv[1];
    }
    int passed = 0;
    int failed = 0;
    for (const TestCase& test : testCases()) {
        if (!filter.empty() && test.name.find(filter) == std::string::npos) {
            continue;
        }
        std::printf("[ RUN  ] %s\n", test.name.c_str());
        try {
            test.fn();
            std::printf("[ PASS ] %s\n", test.name.c_str());
            ++passed;
        } catch (const AssertionFailure& failure) {
            std::printf("[ FAIL ] %s: %s\n", test.name.c_str(), failure.what());
            ++failed;
        } catch (const std::exception& error) {
            std::printf("[ ERROR] %s: %s\n", test.name.c_str(), error.what());
            ++failed;
        }
    }
    std::printf("\n==== %d passed, %d failed ====\n", passed, failed);
    return failed == 0 ? 0 : 1;
}

template <typename T, typename = void>
struct IsStreamable : std::false_type {};

template <typename T>
struct IsStreamable<T, std::void_t<decltype(std::declval<std::ostringstream&>()
                                             << std::declval<const T&>())>>
    : std::true_type {};

template <typename T>
std::string toStringForCheck(const T& value) {
    std::ostringstream stream;
    if constexpr (std::is_enum<T>::value) {
        stream << static_cast<unsigned long long>(
            static_cast<typename std::underlying_type<T>::type>(value));
    } else if constexpr (IsStreamable<T>::value) {
        stream << value;
    } else {
        stream << "<unprintable>";
    }
    return stream.str();
}

} // namespace ss_test

#define SS_TEST_CONCAT_INNER(a, b) a##b
#define SS_TEST_CONCAT(a, b) SS_TEST_CONCAT_INNER(a, b)

#define SS_TEST(name)                                                            \
    static void SS_TEST_CONCAT(ss_test_case_, __LINE__)();                       \
    [[maybe_unused]] static ss_test::Registrar SS_TEST_CONCAT(ss_test_reg_,      \
        __LINE__)(#name, &SS_TEST_CONCAT(ss_test_case_, __LINE__));              \
    static void SS_TEST_CONCAT(ss_test_case_, __LINE__)()

#define SS_FAIL(message) throw ss_test::AssertionFailure(message)

#define SS_CHECK(condition)                                                      \
    do {                                                                         \
        if (!(condition)) {                                                      \
            std::ostringstream ss_check_stream;                                   \
            ss_check_stream << __FILE__ << ':' << __LINE__                       \
                            << " check failed: " #condition;                     \
            SS_FAIL(ss_check_stream.str());                                       \
        }                                                                        \
    } while (0)

#define SS_CHECK_EQ(actual, expected)                                            \
    do {                                                                         \
        auto ss_check_actual = (actual);                                         \
        auto ss_check_expected = (expected);                                     \
        if (!(ss_check_actual == ss_check_expected)) {                            \
            std::ostringstream ss_check_stream;                                   \
            ss_check_stream << __FILE__ << ':' << __LINE__                       \
                            << " expected " #actual " == " #expected " (";       \
            ss_check_stream << ss_test::toStringForCheck(ss_check_actual);       \
            ss_check_stream << ") vs (";                                         \
            ss_check_stream << ss_test::toStringForCheck(ss_check_expected);      \
            ss_check_stream << ')';                                               \
            SS_FAIL(ss_check_stream.str());                                       \
        }                                                                        \
    } while (0)

#define SS_CHECK_NE(actual, expected)                                          \
    do {                                                                         \
        auto ss_check_actual = (actual);                                         \
        auto ss_check_expected = (expected);                                     \
        if (ss_check_actual == ss_check_expected) {                               \
            std::ostringstream ss_check_stream;                                   \
            ss_check_stream << __FILE__ << ':' << __LINE__                       \
                            << " expected " #actual " != " #expected;            \
            SS_FAIL(ss_check_stream.str());                                       \
        }                                                                        \
    } while (0)

#define SS_CHECK_TRUE(condition) SS_CHECK((condition))
#define SS_CHECK_FALSE(condition) SS_CHECK(!(condition))

#define SS_CHECK_GE(actual, expected)                                            \
    do {                                                                         \
        auto ss_check_actual = (actual);                                         \
        auto ss_check_expected = (expected);                                     \
        if (!(ss_check_actual >= ss_check_expected)) {                             \
            std::ostringstream ss_check_stream;                                   \
            ss_check_stream << __FILE__ << ':' << __LINE__                       \
                            << " expected " #actual " >= " #expected " (";       \
            ss_check_stream << ss_test::toStringForCheck(ss_check_actual);       \
            ss_check_stream << ") vs (";                                         \
            ss_check_stream << ss_test::toStringForCheck(ss_check_expected);      \
            ss_check_stream << ')';                                               \
            SS_FAIL(ss_check_stream.str());                                       \
        }                                                                        \
    } while (0)

#define SS_CHECK_GT(actual, expected)                                            \
    do {                                                                         \
        auto ss_check_actual = (actual);                                         \
        auto ss_check_expected = (expected);                                     \
        if (!(ss_check_actual > ss_check_expected)) {                             \
            std::ostringstream ss_check_stream;                                   \
            ss_check_stream << __FILE__ << ':' << __LINE__                       \
                            << " expected " #actual " > " #expected;            \
            SS_FAIL(ss_check_stream.str());                                       \
        }                                                                        \
    } while (0)
