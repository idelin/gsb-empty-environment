#pragma once

#include <cstdio>
#include <functional>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace gpon_test {

struct TestCase {
    const char* name;
    std::function<void()> function;
};

std::vector<TestCase>& registry();

struct Registrar {
    Registrar(const char* name, void (*function)());
};

extern int totalChecks;
extern int totalFailures;
extern int suiteChecks;
extern int suiteFailures;
extern const char* currentSuite;

void reportFailure(const char* file, int line, const std::string& message);

template <typename T>
typename std::enable_if<!std::is_enum<T>::value, std::string>::type
formatValue(const T& value) {
    std::ostringstream stream;
    stream << value;
    return stream.str();
}

template <typename T>
typename std::enable_if<std::is_enum<T>::value, std::string>::type
formatValue(const T& value) {
    using Underlying = typename std::underlying_type<T>::type;
    const long long numeric = static_cast<long long>(static_cast<Underlying>(value));
    return formatValue(numeric);
}

inline std::string formatHex(const std::vector<uint8_t>& bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    for (uint8_t byte : bytes) {
        result.push_back(digits[(byte >> 4) & 0xF]);
        result.push_back(digits[byte & 0xF]);
    }
    return result;
}

} // namespace gpon_test

#define GPON_TEST_CONCAT_INNER(a, b) a##b
#define GPON_TEST_CONCAT(a, b) GPON_TEST_CONCAT_INNER(a, b)

#define GPON_TEST(name)                                                                          \
    static void GPON_TEST_CONCAT(gpon_test_body_, name)();                                       \
    static ::gpon_test::Registrar GPON_TEST_CONCAT(gpon_test_registrar_, name)(                  \
        #name, &GPON_TEST_CONCAT(gpon_test_body_, name));                                       \
    static void GPON_TEST_CONCAT(gpon_test_body_, name)()

#define GPON_CHECK(condition)                                                                    \
    do {                                                                                         \
        ++::gpon_test::totalChecks;                                                               \
        ++::gpon_test::suiteChecks;                                                              \
        if (!(condition)) {                                                                      \
            ::gpon_test::reportFailure(__FILE__, __LINE__, "CHECK failed: " #condition);         \
        }                                                                                        \
    } while (0)

#define GPON_CHECK_EQ(actual, expected)                                                           \
    do {                                                                                         \
        ++::gpon_test::totalChecks;                                                               \
        ++::gpon_test::suiteChecks;                                                              \
        auto gpon_actual_ = (actual);                                                             \
        auto gpon_expected_ = (expected);                                                        \
        if (!(gpon_actual_ == gpon_expected_)) {                                                 \
            std::ostringstream gpon_stream_;                                                      \
            gpon_stream_ << "CHECK_EQ failed: " #actual " == " #expected                            \
                        << " (actual=" << ::gpon_test::formatValue(gpon_actual_)                  \
                        << ", expected=" << ::gpon_test::formatValue(gpon_expected_) << ")";       \
            ::gpon_test::reportFailure(__FILE__, __LINE__, gpon_stream_.str());                  \
        }                                                                                        \
    } while (0)

#define GPON_CHECK_TRUE(condition) GPON_CHECK((condition))
#define GPON_CHECK_FALSE(condition) GPON_CHECK(!(condition))

#define GPON_CHECK_HEX_EQ(actualBytes, expectedHex)                                              \
    do {                                                                                         \
        ++::gpon_test::totalChecks;                                                               \
        ++::gpon_test::suiteChecks;                                                              \
        const std::string gpon_hex_ = ::gpon_test::formatHex(actualBytes);                        \
        if (gpon_hex_ != std::string(expectedHex)) {                                              \
            ::gpon_test::reportFailure(                                                          \
                __FILE__, __LINE__,                                                              \
                std::string("CHECK_HEX_EQ failed: ") + #actualBytes + " expected " +              \
                    (expectedHex) + " got " + gpon_hex_);                                        \
        }                                                                                        \
    } while (0)
