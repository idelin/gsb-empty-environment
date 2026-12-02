#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <vector>

namespace profisafe::v26 {

// CRC1 used by the PROFIsafe F-Parameter record (F_Par_CRC).
constexpr std::uint16_t kFParCrcPolynomial = 0x4EABu;

// CRC2 polynomials from IEC 61784-3-3.  The constants are the low
// (width-1) bits of the generator polynomial; the implicit x^width term is
// handled by the MSB-first shift register.
constexpr std::uint32_t kCrc24Polynomial = 0x5D6DCBu;
constexpr std::uint32_t kCrc32Polynomial = 0xF4ACFB13u;

enum class CrcLength : std::uint8_t {
    Crc24 = 3,
    Crc32 = 4,
};

// Streaming MSB-first CRC routines.  Seeds are masked to the CRC width.
std::uint16_t crc16_f_par_update(std::uint16_t crc,
                                  const std::uint8_t* data,
                                  std::size_t size) noexcept;
std::uint32_t crc24_update(std::uint32_t crc,
                          const std::uint8_t* data,
                          std::size_t size) noexcept;
std::uint32_t crc32_update(std::uint32_t crc,
                           const std::uint8_t* data,
                           std::size_t size) noexcept;

std::uint16_t crc16_f_par(const std::uint8_t* data,
                          std::size_t size,
                          std::uint16_t seed = 0) noexcept;
std::uint16_t crc16_f_par(const std::vector<std::uint8_t>& data,
                          std::uint16_t seed = 0) noexcept;

std::uint32_t crc24(const std::uint8_t* data,
                    std::size_t size,
                    std::uint32_t seed = 0) noexcept;
std::uint32_t crc24(const std::vector<std::uint8_t>& data,
                    std::uint32_t seed = 0) noexcept;

std::uint32_t crc32_f4acfb13(const std::uint8_t* data,
                             std::size_t size,
                             std::uint32_t seed = 0) noexcept;
std::uint32_t crc32_f4acfb13(const std::vector<std::uint8_t>& data,
                             std::uint32_t seed = 0) noexcept;

std::array<std::uint8_t, 3> encode_crc24_big_endian(std::uint32_t value) noexcept;
std::array<std::uint8_t, 4> encode_crc32_big_endian(std::uint32_t value) noexcept;
std::uint32_t decode_crc24_big_endian(const std::uint8_t* bytes) noexcept;
std::uint32_t decode_crc32_big_endian(const std::uint8_t* bytes) noexcept;

// V2.6 CRC2 binding used by this verification library:
//   1. the CRC register starts with the agreed F_Par_CRC (CRC1 seed);
//   2. process F-I/O data followed by the Control/Status octet;
//   3. process the hidden 24-bit MNR as three big-endian octets.
// MNR is never placed on the wire.  The returned value is the raw CRC
// remainder encoded in the CRC2 trailer.
std::uint32_t calculate_crc2(const std::uint8_t* pdu_with_control_status,
                             std::size_t pdu_size,
                             std::uint16_t f_par_crc,
                             std::uint32_t mnr,
                             CrcLength crc_length) noexcept;

std::uint32_t calculate_crc2(const std::vector<std::uint8_t>& pdu_with_control_status,
                            std::uint16_t f_par_crc,
                            std::uint32_t mnr,
                            CrcLength crc_length) noexcept;

} // namespace profisafe::v26
