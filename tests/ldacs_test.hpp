#pragma once

#include <algorithm>
#include <array>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace ldacs::test {

struct TestCase {
    std::string name;
    std::function<void()> function;
};

std::vector<TestCase>& testRegistry();
void registerTestCase(const char* name, std::function<void()> function);

class TestFailure : public std::runtime_error {
public:
    explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

inline std::string toHex(const uint8_t* data, size_t length) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(length * 2);
    for (size_t i = 0; i < length; ++i) {
        result[2 * i] = digits[data[i] >> 4];
        result[2 * i + 1] = digits[data[i] & 0x0F];
    }
    return result;
}

inline std::string toHex(const std::vector<uint8_t>& data) {
    return toHex(data.empty() ? nullptr : data.data(), data.size());
}

inline std::vector<uint8_t> fromHex(const std::string& text) {
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::vector<uint8_t> result;
    for (size_t i = 0; i + 1 < text.size(); i += 2) {
        int high = nibble(text[i]);
        int low = nibble(text[i + 1]);
        if (high < 0 || low < 0) {
            throw TestFailure("invalid hex string: " + text);
        }
        result.push_back(static_cast<uint8_t>((high << 4) | low));
    }
    return result;
}

template <size_t N>
std::array<uint8_t, N> hexArray(const std::string& text) {
    std::vector<uint8_t> bytes = fromHex(text);
    if (bytes.size() != N) {
        throw TestFailure("hex string does not decode to " + std::to_string(N) + " bytes: " + text);
    }
    std::array<uint8_t, N> result{};
    std::copy(bytes.begin(), bytes.end(), result.begin());
    return result;
}

} // namespace ldacs::test

#define LDACS_TEST_CONCAT_INNER(a, b) a##b
#define LDACS_TEST_CONCAT(a, b) LDACS_TEST_CONCAT_INNER(a, b)

#define LDACS_TEST(name)                                                                      \
    static void LDACS_TEST_CONCAT(ldacsTestFunction_, name)();                                \
    namespace {                                                                               \
    struct LDACS_TEST_CONCAT(LdacsTestRegistration_, name) {                                  \
        LDACS_TEST_CONCAT(LdacsTestRegistration_, name)() {                                    \
            ::ldacs::test::registerTestCase(                                                  \
                #name, &LDACS_TEST_CONCAT(ldacsTestFunction_, name));                         \
        }                                                                                     \
    } LDACS_TEST_CONCAT(ldacsTestRegistrationInstance_, name);                                \
    }                                                                                         \
    static void LDACS_TEST_CONCAT(ldacsTestFunction_, name)()

#define LDACS_CHECK(condition)                                                               \
    do {                                                                                      \
        if (!(condition)) {                                                                  \
            std::ostringstream ldacsCheckStream;                                              \
            ldacsCheckStream << "CHECK failed: " #condition << " at " << __FILE__ << ":"        \
                            << __LINE__;                                                      \
            throw ::ldacs::test::TestFailure(ldacsCheckStream.str());                         \
        }                                                                                     \
    } while (false)

#define LDACS_CHECK_EQ(actual, expected)                                                     \
    do {                                                                                      \
        auto ldacsActual = (actual);                                                          \
        auto ldacsExpected = (expected);                                                     \
        if (!(ldacsActual == ldacsExpected)) {                                               \
            std::ostringstream ldacsCheckStream;                                              \
            ldacsCheckStream << "CHECK_EQ failed: " #actual " == " #expected " at "           \
                            << __FILE__ << ":" << __LINE__;                                   \
            throw ::ldacs::test::TestFailure(ldacsCheckStream.str());                         \
        }                                                                                     \
    } while (false)

#define LDACS_CHECK_ERROR(actualOutcome, expectedError)                                        \
    do {                                                                                      \
        ::ldacs::AuthError ldacsError = (actualOutcome).error;                                \
        if (ldacsError != ::ldacs::AuthError::expectedError) {                                \
            std::ostringstream ldacsCheckStream;                                              \
            ldacsCheckStream << "expected AuthError::" #expectedError << " ("                  \
                            << ::ldacs::errorString(::ldacs::AuthError::expectedError)         \
                            << "), got " << ::ldacs::errorString(ldacsError) << " at "         \
                            << __FILE__ << ":" << __LINE__;                                   \
            throw ::ldacs::test::TestFailure(ldacsCheckStream.str());                         \
        }                                                                                     \
    } while (false)

#define LDACS_CHECK_BYTES_EQ(actual, expectedHex)                                             \
    do {                                                                                      \
        std::vector<uint8_t> ldacsExpectedBytes = ::ldacs::test::fromHex(expectedHex);       \
        std::vector<uint8_t> ldacsActualBytes = (actual);                                    \
        if (ldacsActualBytes != ldacsExpectedBytes) {                                        \
            std::ostringstream ldacsCheckStream;                                              \
            ldacsCheckStream << "BYTE mismatch at " << __FILE__ << ":" << __LINE__            \
                            << " expected=" << ::ldacs::test::toHex(ldacsExpectedBytes)      \
                            << " actual=" << ::ldacs::test::toHex(ldacsActualBytes);          \
            throw ::ldacs::test::TestFailure(ldacsCheckStream.str());                         \
        }                                                                                     \
    } while (false)
