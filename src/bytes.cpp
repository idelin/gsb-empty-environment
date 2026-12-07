#include "pkmv2/bytes.hpp"

#include <cctype>

namespace pkmv2 {

Bytes makeBytes(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

std::string toHex(const Byte* data, std::size_t size) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string result;
    result.resize(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        result[i * 2] = kDigits[data[i] >> 4];
        result[i * 2 + 1] = kDigits[data[i] & 0x0F];
    }
    return result;
}

std::string toHex(const Bytes& data) {
    return toHex(data.data(), data.size());
}

Bytes fromHex(const std::string& hex) {
    if ((hex.size() % 2) != 0) {
        return {};
    }
    Bytes result;
    result.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        auto nibble = [](char ch) -> int {
            if (ch >= '0' && ch <= '9') return ch - '0';
            if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
            if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
            return -1;
        };
        const int high = nibble(hex[i]);
        const int low = nibble(hex[i + 1]);
        if (high < 0 || low < 0) {
            return {};
        }
        result.push_back(static_cast<Byte>((high << 4) | low));
    }
    return result;
}

void secureZero(Byte* data, std::size_t size) {
    if (data == nullptr || size == 0) {
        return;
    }
    volatile Byte zero = 0;
    for (std::size_t i = 0; i < size; ++i) {
        volatile Byte* pointer = data + i;
        *pointer = zero;
    }
}

bool constantTimeEquals(const Byte* left, const Byte* right, std::size_t size) {
    if (left == nullptr || right == nullptr) {
        return false;
    }
    volatile Byte difference = 0;
    for (std::size_t i = 0; i < size; ++i) {
        difference = static_cast<Byte>(difference ^ left[i] ^ right[i]);
    }
    return difference == 0;
}

std::uint16_t loadBe16(const Byte* data) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) | data[1]);
}

std::uint32_t loadBe32(const Byte* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint64_t loadBe64(const Byte* data) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value = (value << 8) | data[i];
    }
    return value;
}

void storeBe16(Byte* out, std::uint16_t value) {
    out[0] = static_cast<Byte>(value >> 8);
    out[1] = static_cast<Byte>(value);
}

void storeBe32(Byte* out, std::uint32_t value) {
    out[0] = static_cast<Byte>(value >> 24);
    out[1] = static_cast<Byte>(value >> 16);
    out[2] = static_cast<Byte>(value >> 8);
    out[3] = static_cast<Byte>(value);
}

void storeBe64(Byte* out, std::uint64_t value) {
    for (int i = 7; i >= 0; --i) {
        out[i] = static_cast<Byte>(value & 0xFFU);
        value >>= 8;
    }
}

std::uint32_t loadLe32(const Byte* data) {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8) |
           (static_cast<std::uint32_t>(data[2]) << 16) |
           (static_cast<std::uint32_t>(data[3]) << 24);
}

void storeLe32(Byte* out, std::uint32_t value) {
    out[0] = static_cast<Byte>(value);
    out[1] = static_cast<Byte>(value >> 8);
    out[2] = static_cast<Byte>(value >> 16);
    out[3] = static_cast<Byte>(value >> 24);
}

}  // namespace pkmv2
