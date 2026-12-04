#include "teap/bytes.hpp"

#include <cctype>
#include <stdexcept>

namespace teap {

std::string to_hex(ByteView bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(bytes.size() * 2);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        result[i * 2] = digits[(bytes[i] >> 4) & 0x0F];
        result[i * 2 + 1] = digits[bytes[i] & 0x0F];
    }
    return result;
}

Bytes from_hex(const std::string& text) {
    if (text.size() % 2 != 0) {
        throw std::invalid_argument("hex input has odd length");
    }
    auto nibble = [](char c) -> int {
        unsigned char value = static_cast<unsigned char>(c);
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        (void)value;
        throw std::invalid_argument("invalid hex digit");
    };
    Bytes result;
    result.resize(text.size() / 2);
    for (std::size_t i = 0; i < result.size(); ++i) {
        result[i] = static_cast<Byte>((nibble(text[i * 2]) << 4) | nibble(text[i * 2 + 1]));
    }
    return result;
}

} // namespace teap
