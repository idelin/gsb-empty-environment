#include "calypso/common.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace calypso {

namespace {

constexpr char kHexDigits[] = "0123456789abcdef";

int hexValue(char c) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    (void)uc;
    return -1;
}

}  // namespace

std::string hexEncode(const Byte* data, std::size_t size) {
    std::string result;
    result.resize(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        result[i * 2] = kHexDigits[data[i] >> 4];
        result[i * 2 + 1] = kHexDigits[data[i] & 0x0F];
    }
    return result;
}

std::string hexEncode(const Bytes& data) {
    return hexEncode(data.data(), data.size());
}

Bytes hexDecode(const std::string& text) {
    if ((text.size() % 2) != 0) {
        throw CalypsoError(ErrorCode::InvalidArgument, "hex string has odd length");
    }
    Bytes result;
    result.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const int high = hexValue(text[i]);
        const int low = hexValue(text[i + 1]);
        if (high < 0 || low < 0) {
            throw CalypsoError(ErrorCode::InvalidArgument, "hex string contains a non-hex character");
        }
        result.push_back(static_cast<Byte>((high << 4) | low));
    }
    return result;
}

Bytes concatBytes(std::initializer_list<Bytes> parts) {
    std::size_t total = 0;
    for (const Bytes& part : parts) total += part.size();
    Bytes result;
    result.reserve(total);
    for (const Bytes& part : parts) result.insert(result.end(), part.begin(), part.end());
    return result;
}

Bytes concatBytes(const Byte* first, std::size_t first_size, const Bytes& second) {
    Bytes result;
    result.reserve(first_size + second.size());
    result.insert(result.end(), first, first + first_size);
    result.insert(result.end(), second.begin(), second.end());
    return result;
}

bool constantTimeEqual(const Byte* left, std::size_t left_size,
                       const Byte* right, std::size_t right_size) {
    if (left_size != right_size) return false;
    Byte difference = 0;
    for (std::size_t i = 0; i < left_size; ++i) {
        difference |= static_cast<Byte>(left[i] ^ right[i]);
    }
    return difference == 0;
}

bool constantTimeEqual(const Bytes& left, const Bytes& right) {
    return constantTimeEqual(left.data(), left.size(), right.data(), right.size());
}

bool constantTimeEqual(const Key16& left, const Key16& right) {
    return constantTimeEqual(left.data(), left.size(), right.data(), right.size());
}

void secureWipe(void* data, std::size_t size) {
    if (data == nullptr || size == 0) return;
    volatile Byte* pointer = static_cast<volatile Byte*>(data);
    for (std::size_t i = 0; i < size; ++i) pointer[i] = 0;
}

void secureWipe(Bytes& data) {
    if (!data.empty()) secureWipe(data.data(), data.size());
    data.clear();
    data.shrink_to_fit();
}

void secureWipe(Key16& key) {
    secureWipe(key.data(), key.size());
}

Byte beU8(std::uint32_t value) {
    return static_cast<Byte>(value & 0xFF);
}

Bytes beU16(std::uint16_t value) {
    return {static_cast<Byte>((value >> 8) & 0xFF), static_cast<Byte>(value & 0xFF)};
}

Bytes beU32(std::uint32_t value) {
    return {static_cast<Byte>((value >> 24) & 0xFF),
            static_cast<Byte>((value >> 16) & 0xFF),
            static_cast<Byte>((value >> 8) & 0xFF),
            static_cast<Byte>(value & 0xFF)};
}

Bytes beU64(std::uint64_t value) {
    Bytes result(8);
    for (int i = 7; i >= 0; --i) {
        result[static_cast<std::size_t>(i)] = static_cast<Byte>(value & 0xFF);
        value >>= 8;
    }
    return result;
}

std::uint16_t readBeU16(const Byte* data) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) | data[1]);
}

std::uint32_t readBeU32(const Byte* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint64_t readBeU64(const Byte* data) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) value = (value << 8) | data[i];
    return value;
}

}  // namespace calypso
