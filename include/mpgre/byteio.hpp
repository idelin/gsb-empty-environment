#ifndef MPGRE_BYTEIO_HPP
#define MPGRE_BYTEIO_HPP

#include <cstddef>
#include <cstdint>

// Big-endian (network byte order) accessors. The verifier performs every
// bounds check before dereferencing these helpers.
namespace mpgre {

inline std::uint16_t loadBe16(const std::uint8_t* pointer) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(pointer[0]) << 8) |
        static_cast<std::uint16_t>(pointer[1]));
}

inline std::uint32_t loadBe32(const std::uint8_t* pointer) {
    return (static_cast<std::uint32_t>(pointer[0]) << 24) |
           (static_cast<std::uint32_t>(pointer[1]) << 16) |
           (static_cast<std::uint32_t>(pointer[2]) << 8) |
           static_cast<std::uint32_t>(pointer[3]);
}

inline void storeBe16(std::uint8_t* pointer, std::uint16_t value) {
    pointer[0] = static_cast<std::uint8_t>(value >> 8);
    pointer[1] = static_cast<std::uint8_t>(value & 0x00FFU);
}

inline void storeBe32(std::uint8_t* pointer, std::uint32_t value) {
    pointer[0] = static_cast<std::uint8_t>((value >> 24) & 0x000000FFU);
    pointer[1] = static_cast<std::uint8_t>((value >> 16) & 0x000000FFU);
    pointer[2] = static_cast<std::uint8_t>((value >> 8) & 0x000000FFU);
    pointer[3] = static_cast<std::uint8_t>(value & 0x000000FFU);
}

} // namespace mpgre

#endif // MPGRE_BYTEIO_HPP
