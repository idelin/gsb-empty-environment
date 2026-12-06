#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "rail50159/common.hpp"

namespace rail50159 {

inline void writeU16Le(std::uint8_t* target, std::uint16_t value) {
    target[0] = static_cast<std::uint8_t>(value & 0xFFU);
    target[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
}

inline void writeU32Le(std::uint8_t* target, std::uint32_t value) {
    target[0] = static_cast<std::uint8_t>(value & 0xFFU);
    target[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    target[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
    target[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
}

inline void writeU64Le(std::uint8_t* target, std::uint64_t value) {
    for (std::size_t index = 0; index < 8; ++index) {
        target[index] = static_cast<std::uint8_t>((value >> (8U * index)) & 0xFFU);
    }
}

inline std::uint16_t readU16Le(const std::uint8_t* source) {
    return static_cast<std::uint16_t>(source[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(source[1]) << 8);
}

inline std::uint32_t readU32Le(const std::uint8_t* source) {
    return static_cast<std::uint32_t>(source[0]) |
           (static_cast<std::uint32_t>(source[1]) << 8) |
           (static_cast<std::uint32_t>(source[2]) << 16) |
           (static_cast<std::uint32_t>(source[3]) << 24);
}

inline std::uint64_t readU64Le(const std::uint8_t* source) {
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < 8; ++index) {
        value |= static_cast<std::uint64_t>(source[index]) << (8U * index);
    }
    return value;
}

inline void appendU16Le(Bytes& output, std::uint16_t value) {
    std::uint8_t buffer[2];
    writeU16Le(buffer, value);
    output.insert(output.end(), buffer, buffer + sizeof(buffer));
}

inline void appendU32Le(Bytes& output, std::uint32_t value) {
    std::uint8_t buffer[4];
    writeU32Le(buffer, value);
    output.insert(output.end(), buffer, buffer + sizeof(buffer));
}

inline void appendU64Le(Bytes& output, std::uint64_t value) {
    std::uint8_t buffer[8];
    writeU64Le(buffer, value);
    output.insert(output.end(), buffer, buffer + sizeof(buffer));
}

inline bool constantTimeEqual(const std::uint8_t* left, const std::uint8_t* right,
                              std::size_t length) {
    std::uint8_t difference = 0;
    for (std::size_t index = 0; index < length; ++index) {
        difference = static_cast<std::uint8_t>(difference ^ left[index] ^ right[index]);
    }
    return difference == 0;
}

inline std::string toHex(const std::uint8_t* data, std::size_t length) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(length * 2U);
    for (std::size_t index = 0; index < length; ++index) {
        result[index * 2U] = digits[data[index] >> 4];
        result[index * 2U + 1U] = digits[data[index] & 0x0FU];
    }
    return result;
}

}  // namespace rail50159
