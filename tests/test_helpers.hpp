#pragma once

#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "hdcp23/bytes.hpp"

namespace hdcp23_test {

inline std::uint8_t hex_nibble(char value) {
    if (value >= '0' && value <= '9') return static_cast<std::uint8_t>(value - '0');
    if (value >= 'a' && value <= 'f') return static_cast<std::uint8_t>(value - 'a' + 10);
    if (value >= 'A' && value <= 'F') return static_cast<std::uint8_t>(value - 'A' + 10);
    throw std::invalid_argument("invalid hexadecimal character");
}

inline std::vector<std::uint8_t> hex_bytes(const std::string& hex) {
    if ((hex.size() % 2) != 0) {
        throw std::invalid_argument("hexadecimal string has odd length");
    }
    std::vector<std::uint8_t> result;
    result.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        result.push_back(static_cast<std::uint8_t>((hex_nibble(hex[i]) << 4) |
                                                  hex_nibble(hex[i + 1])));
    }
    return result;
}

inline hdcp23::ByteVector as_bytes(const std::string& text) {
    return hdcp23::ByteVector(text.begin(), text.end());
}

template <std::size_t N>
std::array<std::uint8_t, N> hex_array(const std::string& hex) {
    const std::vector<std::uint8_t> bytes = hex_bytes(hex);
    if (bytes.size() != N) {
        throw std::invalid_argument("hexadecimal length does not match array size");
    }
    std::array<std::uint8_t, N> result{};
    std::copy(bytes.begin(), bytes.end(), result.begin());
    return result;
}

}  // namespace hdcp23_test
