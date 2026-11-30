#pragma once

#include <cstddef>
#include <cstdint>

namespace iscsi {

inline std::uint16_t load_be16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8u) |
        static_cast<std::uint16_t>(data[1]));
}

inline std::uint32_t load_be24(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 16u) |
           (static_cast<std::uint32_t>(data[1]) << 8u) |
           static_cast<std::uint32_t>(data[2]);
}

inline std::uint32_t load_be32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24u) |
           (static_cast<std::uint32_t>(data[1]) << 16u) |
           (static_cast<std::uint32_t>(data[2]) << 8u) |
           static_cast<std::uint32_t>(data[3]);
}

inline std::uint64_t load_be64(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint64_t>(load_be32(data)) << 32u) |
           static_cast<std::uint64_t>(load_be32(data + 4));
}

inline void store_be16(std::uint8_t* data, std::uint16_t value) noexcept {
    data[0] = static_cast<std::uint8_t>((value >> 8u) & 0xffu);
    data[1] = static_cast<std::uint8_t>(value & 0xffu);
}

inline void store_be24(std::uint8_t* data, std::uint32_t value) noexcept {
    data[0] = static_cast<std::uint8_t>((value >> 16u) & 0xffu);
    data[1] = static_cast<std::uint8_t>((value >> 8u) & 0xffu);
    data[2] = static_cast<std::uint8_t>(value & 0xffu);
}

inline void store_be32(std::uint8_t* data, std::uint32_t value) noexcept {
    data[0] = static_cast<std::uint8_t>((value >> 24u) & 0xffu);
    data[1] = static_cast<std::uint8_t>((value >> 16u) & 0xffu);
    data[2] = static_cast<std::uint8_t>((value >> 8u) & 0xffu);
    data[3] = static_cast<std::uint8_t>(value & 0xffu);
}

inline void store_be64(std::uint8_t* data, std::uint64_t value) noexcept {
    store_be32(data, static_cast<std::uint32_t>(value >> 32u));
    store_be32(data + 4, static_cast<std::uint32_t>(value & 0xffffffffu));
}

} // namespace iscsi
