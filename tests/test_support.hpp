#pragma once

#include "p25_security/common.hpp"

#include <array>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace p25test {

inline int& check_count() {
    static int value = 0;
    return value;
}

inline int& failure_count() {
    static int value = 0;
    return value;
}

inline void check_failed(const char* expression, const char* file, int line) {
    ++failure_count();
    std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", file, line, expression);
}

template <std::size_t Size>
std::array<p25sec::Byte, Size> to_array(const p25sec::Bytes& bytes) {
    std::array<p25sec::Byte, Size> result{};
    if (bytes.size() == Size) {
        std::copy(bytes.begin(), bytes.end(), result.begin());
    }
    return result;
}

inline p25sec::Mi mi_hex(const std::string& text) {
    return to_array<9>(p25sec::hex_decode(text));
}

inline p25sec::Rs rs_hex(const std::string& text) {
    return to_array<10>(p25sec::hex_decode(text));
}

inline p25sec::Aes128Key key128_hex(const std::string& text) {
    return to_array<16>(p25sec::hex_decode(text));
}

inline p25sec::Aes256Key key256_hex(const std::string& text) {
    return to_array<32>(p25sec::hex_decode(text));
}

} // namespace p25test

#define P25_CHECK(expression)                                                                   \
    do {                                                                                        \
        ++p25test::check_count();                                                              \
        if (!(expression)) {                                                                    \
            p25test::check_failed(#expression, __FILE__, __LINE__);                              \
        }                                                                                       \
    } while (0)

#define P25_CHECK_EQ(actual, expected)                                                          \
    do {                                                                                        \
        ++p25test::check_count();                                                              \
        const auto p25_actual = (actual);                                                      \
        const auto p25_expected = (expected);                                                    \
        if (!(p25_actual == p25_expected)) {                                                    \
            p25test::check_failed(#actual " == " #expected, __FILE__, __LINE__);               \
            std::fprintf(stderr, "  actual=%llu expected=%llu\n",                                \
                         static_cast<unsigned long long>(p25_actual),                           \
                         static_cast<unsigned long long>(p25_expected));                          \
        }                                                                                       \
    } while (0)

#define P25_CHECK_BYTES(actual_bytes, expected_hex)                                             \
    do {                                                                                        \
        ++p25test::check_count();                                                              \
        const std::string p25_actual_hex = p25sec::hex_encode(actual_bytes);                  \
        const std::string p25_expected_hex = (expected_hex);                                    \
        if (p25_actual_hex != p25_expected_hex) {                                               \
            p25test::check_failed(#actual_bytes " == " #expected_hex, __FILE__, __LINE__);      \
            std::fprintf(stderr, "  actual=%s\n  expected=%s\n", p25_actual_hex.c_str(),          \
                         p25_expected_hex.c_str());                                            \
        }                                                                                       \
    } while (0)
