#pragma once

#include "gsb/mesh.hpp"
#include "test_aes.hpp"

#include <algorithm>
#include <string>

namespace gsb::mesh::test_support {

inline Bytes hex_bytes(const std::string& text) {
    Bytes result;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
        const int high = nibble(text[i]);
        const int low = nibble(text[i + 1]);
        if (high < 0 || low < 0) return {};
        result.push_back(static_cast<Byte>((high << 4) | low));
    }
    return result;
}

inline AesKey hex_key(const std::string& text) {
    Bytes bytes = hex_bytes(text);
    AesKey key{};
    if (bytes.size() == kAesKeySize) {
        std::copy(bytes.begin(), bytes.end(), key.begin());
    }
    return key;
}

inline std::string to_hex(ByteSpan bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(bytes.size() * 2);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        result[i * 2] = digits[(bytes[i] >> 4) & 0x0F];
        result[i * 2 + 1] = digits[bytes[i] & 0x0F];
    }
    return result;
}

} // namespace gsb::mesh::test_support
