#pragma once

#include "pgp/packet.hpp"
#include "pgp/types.hpp"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>

namespace test {

inline int failures = 0;

inline pgp::Bytes bytes(std::initializer_list<unsigned int> values) {
    pgp::Bytes output;
    output.reserve(values.size());
    for (unsigned int value : values) {
        output.push_back(static_cast<std::uint8_t>(value));
    }
    return output;
}

inline void append(pgp::Bytes& destination, const pgp::Bytes& source) {
    destination.insert(destination.end(), source.begin(), source.end());
}

inline void append_u16(pgp::Bytes& destination, std::uint16_t value) {
    destination.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    destination.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

inline pgp::Bytes new_packet(std::uint8_t tag, const pgp::Bytes& body) {
    pgp::Bytes output;
    output.push_back(static_cast<std::uint8_t>(0xC0U | tag));
    if (body.size() < 192U) {
        output.push_back(static_cast<std::uint8_t>(body.size()));
    } else if (body.size() <= 8383U) {
        const std::size_t encoded = body.size() - 192U;
        output.push_back(
            static_cast<std::uint8_t>(192U + (encoded >> 8U)));
        output.push_back(static_cast<std::uint8_t>(encoded & 0xFFU));
    } else {
        output.push_back(0xFFU);
        const std::uint32_t size = static_cast<std::uint32_t>(body.size());
        output.push_back(static_cast<std::uint8_t>((size >> 24U) & 0xFFU));
        output.push_back(static_cast<std::uint8_t>((size >> 16U) & 0xFFU));
        output.push_back(static_cast<std::uint8_t>((size >> 8U) & 0xFFU));
        output.push_back(static_cast<std::uint8_t>(size & 0xFFU));
    }
    append(output, body);
    return output;
}

inline void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        ++failures;
    }
}

inline void check_code(pgp::ErrorCode actual, pgp::ErrorCode expected,
                       const char* expression, int line) {
    if (actual != expected) {
        std::cerr << "FAIL line " << line << ": " << expression
                  << " expected " << pgp::to_string(expected) << " got "
                  << pgp::to_string(actual) << '\n';
        ++failures;
    }
}

inline int finish() {
    if (failures == 0) {
        std::cout << "OK\n";
        return 0;
    }
    std::cerr << failures << " failure(s)\n";
    return 1;
}

}  // namespace test

#define CHECK_TRUE(expression) \
    ::test::check(static_cast<bool>(expression), #expression, __LINE__)
#define CHECK_FALSE(expression) \
    ::test::check(!static_cast<bool>(expression), #expression, __LINE__)
#define CHECK_CODE(actual, expected) \
    ::test::check_code((actual), (expected), #actual, __LINE__)
