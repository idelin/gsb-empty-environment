#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace simcrypt {

using Bytes = std::vector<std::uint8_t>;

// Big-endian (network byte order) primitive accessors used by the
// SimulCrypt header and TLV encoders/decoders.

inline std::uint16_t readBeU16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                      static_cast<std::uint16_t>(p[1]));
}

inline std::uint32_t readBeU32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline void writeBeU16(std::uint8_t* p, std::uint16_t value) noexcept {
    p[0] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    p[1] = static_cast<std::uint8_t>(value & 0xFFu);
}

inline void writeBeU32(std::uint8_t* p, std::uint32_t value) noexcept {
    p[0] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    p[1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    p[3] = static_cast<std::uint8_t>(value & 0xFFu);
}

template <typename Container>
void appendBeU16(Container& out, std::uint16_t value) {
    const std::uint8_t bytes[2] = {
        static_cast<std::uint8_t>((value >> 8) & 0xFFu),
        static_cast<std::uint8_t>(value & 0xFFu)};
    out.insert(out.end(), bytes, bytes + 2);
}

template <typename Container>
void appendBeU8(Container& out, std::uint8_t value) {
    out.push_back(value);
}

}  // namespace simcrypt
