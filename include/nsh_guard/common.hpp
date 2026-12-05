#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nshguard {

using Bytes = std::vector<std::uint8_t>;

inline char hexNibble(std::uint8_t value) {
    return static_cast<char>(value < 10 ? '0' + value : 'a' + (value - 10));
}

inline std::string hexEncode(const Bytes& data) {
    std::string result;
    result.resize(data.size() * 2U);
    for (std::size_t i = 0; i < data.size(); ++i) {
        result[i * 2U] = hexNibble(static_cast<std::uint8_t>(data[i] >> 4));
        result[i * 2U + 1U] = hexNibble(static_cast<std::uint8_t>(data[i] & 0x0FU));
    }
    return result;
}

inline int hexValue(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

inline Bytes hexDecode(const std::string& text) {
    Bytes result;
    if ((text.size() % 2U) != 0U) return result;
    result.reserve(text.size() / 2U);
    for (std::size_t i = 0; i < text.size(); i += 2U) {
        const int high = hexValue(text[i]);
        const int low = hexValue(text[i + 1U]);
        if (high < 0 || low < 0) return Bytes{};
        result.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return result;
}

}  // namespace nshguard
