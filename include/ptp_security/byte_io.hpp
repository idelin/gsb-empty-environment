#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ptpsec {

using ByteVector = std::vector<std::uint8_t>;

inline std::uint16_t readBe16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) |
                                      static_cast<std::uint16_t>(data[1]));
}

inline std::uint32_t readBe32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

inline std::uint64_t readBe64(const std::uint8_t* data) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value = (value << 8) | data[i];
    }
    return value;
}

inline void writeBe16(std::uint8_t* data, std::uint16_t value) {
    data[0] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    data[1] = static_cast<std::uint8_t>(value & 0xFFU);
}

inline void writeBe32(std::uint8_t* data, std::uint32_t value) {
    data[0] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
    data[1] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
    data[2] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    data[3] = static_cast<std::uint8_t>(value & 0xFFU);
}

inline void writeBe64(std::uint8_t* data, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        data[i] = static_cast<std::uint8_t>((value >> (56 - 8 * i)) & 0xFFU);
    }
}

std::string toHex(const std::uint8_t* data, std::size_t length);
std::string toHex(const ByteVector& value);
ByteVector fromHex(std::string_view text);

bool constantTimeEquals(const std::uint8_t* left, const std::uint8_t* right,
                        std::size_t length);
bool constantTimeEquals(const ByteVector& left, const ByteVector& right);

} // namespace ptpsec
