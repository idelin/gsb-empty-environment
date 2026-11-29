#pragma once

#include <cstddef>
#include <cstdint>

namespace ibrc {
namespace detail {

inline void store_be16(std::uint8_t* out, std::uint16_t value) noexcept {
    out[0] = static_cast<std::uint8_t>(value >> 8);
    out[1] = static_cast<std::uint8_t>(value);
}

inline void store_be24(std::uint8_t* out, std::uint32_t value) noexcept {
    out[0] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    out[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    out[2] = static_cast<std::uint8_t>(value & 0xFFu);
}

inline void store_be32(std::uint8_t* out, std::uint32_t value) noexcept {
    out[0] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    out[1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    out[2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    out[3] = static_cast<std::uint8_t>(value & 0xFFu);
}

inline void store_be64(std::uint8_t* out, std::uint64_t value) noexcept {
    out[0] = static_cast<std::uint8_t>((value >> 56) & 0xFFu);
    out[1] = static_cast<std::uint8_t>((value >> 48) & 0xFFu);
    out[2] = static_cast<std::uint8_t>((value >> 40) & 0xFFu);
    out[3] = static_cast<std::uint8_t>((value >> 32) & 0xFFu);
    out[4] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    out[5] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    out[6] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    out[7] = static_cast<std::uint8_t>(value & 0xFFu);
}

inline std::uint16_t load_be16(const std::uint8_t* in) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(in[0]) << 8) |
        static_cast<std::uint16_t>(in[1]));
}

inline std::uint32_t load_be24(const std::uint8_t* in) noexcept {
    return (static_cast<std::uint32_t>(in[0]) << 16) |
           (static_cast<std::uint32_t>(in[1]) << 8) |
           static_cast<std::uint32_t>(in[2]);
}

inline std::uint32_t load_be32(const std::uint8_t* in) noexcept {
    return (static_cast<std::uint32_t>(in[0]) << 24) |
           (static_cast<std::uint32_t>(in[1]) << 16) |
           (static_cast<std::uint32_t>(in[2]) << 8) |
           static_cast<std::uint32_t>(in[3]);
}

inline std::uint64_t load_be64(const std::uint8_t* in) noexcept {
    return (static_cast<std::uint64_t>(in[0]) << 56) |
           (static_cast<std::uint64_t>(in[1]) << 48) |
           (static_cast<std::uint64_t>(in[2]) << 40) |
           (static_cast<std::uint64_t>(in[3]) << 32) |
           (static_cast<std::uint64_t>(in[4]) << 24) |
           (static_cast<std::uint64_t>(in[5]) << 16) |
           (static_cast<std::uint64_t>(in[6]) << 8) |
           static_cast<std::uint64_t>(in[7]);
}

}  // namespace detail
}  // namespace ibrc
