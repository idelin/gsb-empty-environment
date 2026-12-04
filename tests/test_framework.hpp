#pragma once

#include "isa100/types.hpp"

#include <cstdio>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace isa100_test {

struct TestCase {
    const char* name;
    std::function<void()> function;
};

std::vector<TestCase>& registry();
int& failure_count();
void report_failure(const char* file, int line, const std::string& expression);

struct Registrar {
    Registrar(const char* name, void (*function)()) {
        registry().push_back(TestCase{name, std::function<void()>(function)});
    }
};

inline std::string hex_encode(const isa100::Byte* data, std::size_t size) {
    static const char digits[] = "0123456789abcdef";
    std::string output;
    output.resize(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        output[2 * i] = digits[data[i] >> 4];
        output[2 * i + 1] = digits[data[i] & 0x0Fu];
    }
    return output;
}

inline std::string hex_encode(const isa100::Bytes& bytes) {
    return hex_encode(bytes.data(), bytes.size());
}

inline isa100::Bytes hex_decode(const std::string& hex) {
    isa100::Bytes output;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        const int high = nibble(hex[i]);
        const int low = nibble(hex[i + 1]);
        if (high < 0 || low < 0) {
            throw std::invalid_argument("invalid hex string: " + hex);
        }
        output.push_back(static_cast<isa100::Byte>((high << 4) | low));
    }
    return output;
}

inline std::array<isa100::Byte, 16> hex16(const std::string& hex) {
    const isa100::Bytes bytes = hex_decode(hex);
    if (bytes.size() != 16) {
        throw std::invalid_argument("hex16 expects 32 hex chars");
    }
    std::array<isa100::Byte, 16> result{};
    for (int i = 0; i < 16; ++i) result[i] = bytes[i];
    return result;
}

template <std::size_t N>
inline std::array<isa100::Byte, N> hex_array(const std::string& hex) {
    const isa100::Bytes bytes = hex_decode(hex);
    if (bytes.size() != N) {
        throw std::invalid_argument("hex length mismatch for fixed array");
    }
    std::array<isa100::Byte, N> result{};
    for (std::size_t i = 0; i < N; ++i) result[i] = bytes[i];
    return result;
}

} // namespace isa100_test

#define TEST_CASE(name)                                                                             \
    static void name();                                                                           \
    static ::isa100_test::Registrar registrar_##name(#name, name);                                \
    static void name()

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            ::isa100_test::report_failure(__FILE__, __LINE__, #condition);                         \
        }                                                                                          \
    } while (0)

#define CHECK_EQ(actual, expected)                                                                  \
    do {                                                                                           \
        auto check_actual_ = (actual);                                                             \
        auto check_expected_ = (expected);                                                        \
        if (!(check_actual_ == check_expected_)) {                                                 \
            std::ostringstream check_stream_;                                                      \
            check_stream_ << #actual " == " #expected;                                             \
            ::isa100_test::report_failure(__FILE__, __LINE__, check_stream_.str());                \
        }                                                                                          \
    } while (0)

#define CHECK_STATUS_OK(status)                                                                   \
    do {                                                                                           \
        const isa100::Status& check_status_ = (status);                                            \
        if (!check_status_.ok()) {                                                                 \
            std::ostringstream check_stream_;                                                      \
            check_stream_ << "status " << isa100::error_code_name(check_status_.code) << ": "      \
                          << check_status_.message;                                                \
            ::isa100_test::report_failure(__FILE__, __LINE__, check_stream_.str());                \
        }                                                                                          \
    } while (0)

#define CHECK_ERROR_CODE(result, expected_code)                                                    \
    do {                                                                                           \
        const auto& check_result_ = (result);                                                      \
        if (check_result_.ok()) {                                                                  \
            ::isa100_test::report_failure(__FILE__, __LINE__,                                      \
                                          std::string("expected error ") +                         \
                                              isa100::error_code_name(expected_code) +            \
                                              ", got success");                                    \
        } else if (check_result_.status().code != (expected_code)) {                               \
            std::ostringstream check_stream_;                                                      \
            check_stream_ << "expected " << isa100::error_code_name(expected_code) << ", got "     \
                          << isa100::error_code_name(check_result_.status().code) << " ("          \
                          << check_result_.status().message << ")";                                \
            ::isa100_test::report_failure(__FILE__, __LINE__, check_stream_.str());                \
        }                                                                                          \
    } while (0)
