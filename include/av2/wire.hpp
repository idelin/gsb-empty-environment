#pragma once

#include "av2/common.hpp"

#include <cstddef>
#include <cstdint>

namespace av2 {

inline void appendU16Le(Bytes& output, std::uint16_t value) noexcept {
    output.push_back(static_cast<std::uint8_t>(value));
    output.push_back(static_cast<std::uint8_t>(value >> 8U));
}

inline void appendU32Le(Bytes& output, std::uint32_t value) noexcept {
    output.push_back(static_cast<std::uint8_t>(value));
    output.push_back(static_cast<std::uint8_t>(value >> 8U));
    output.push_back(static_cast<std::uint8_t>(value >> 16U));
    output.push_back(static_cast<std::uint8_t>(value >> 24U));
}

inline std::uint16_t readU16Le(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0]) |
        static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(data[1]) << 8U));
}

inline std::uint32_t readU32Le(const std::uint8_t* data) noexcept {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           (static_cast<std::uint32_t>(data[2]) << 16U) |
           (static_cast<std::uint32_t>(data[3]) << 24U);
}

}  // namespace av2
