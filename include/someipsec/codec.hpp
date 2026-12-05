#ifndef SOMEIPSEC_CODEC_HPP
#define SOMEIPSEC_CODEC_HPP

#include <cstddef>
#include <cstdint>
#include <vector>

#include "someipsec/types.hpp"

namespace someipsec {

// SOME/IP uses network byte order (big endian) for every multi-byte field.
inline std::uint16_t readU16(const Byte* data) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8) |
        static_cast<std::uint16_t>(data[1]));
}

inline std::uint32_t readU24(const Byte* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 16) |
           (static_cast<std::uint32_t>(data[1]) << 8) |
           static_cast<std::uint32_t>(data[2]);
}

inline std::uint32_t readU32(const Byte* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

inline void writeU16(Byte* data, std::uint16_t value) noexcept {
    data[0] = static_cast<Byte>(value >> 8);
    data[1] = static_cast<Byte>(value);
}

inline void writeU32(Byte* data, std::uint32_t value) noexcept {
    data[0] = static_cast<Byte>(value >> 24);
    data[1] = static_cast<Byte>(value >> 16);
    data[2] = static_cast<Byte>(value >> 8);
    data[3] = static_cast<Byte>(value);
}

inline void appendU16(std::vector<Byte>& out, std::uint16_t value) {
    out.push_back(static_cast<Byte>(value >> 8));
    out.push_back(static_cast<Byte>(value));
}

inline void appendU24(std::vector<Byte>& out, std::uint32_t value) {
    out.push_back(static_cast<Byte>(value >> 16));
    out.push_back(static_cast<Byte>(value >> 8));
    out.push_back(static_cast<Byte>(value));
}

inline void appendU32(std::vector<Byte>& out, std::uint32_t value) {
    out.push_back(static_cast<Byte>(value >> 24));
    out.push_back(static_cast<Byte>(value >> 16));
    out.push_back(static_cast<Byte>(value >> 8));
    out.push_back(static_cast<Byte>(value));
}

}  // namespace someipsec

#endif
