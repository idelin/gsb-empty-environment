#ifndef SCTP_FW_CRC32C_H
#define SCTP_FW_CRC32C_H

#include <cstddef>
#include <cstdint>

namespace sctp_fw {

// Castagnoli CRC32C (reflected polynomial 0x82F63B78).
std::uint32_t crc32c(const std::uint8_t* data, std::size_t length) noexcept;

// SCTP checksum: the 32-bit Checksum field (bytes 8..11) is treated as zero,
// while the first eight header bytes and the entire payload are included.
std::uint32_t sctp_checksum(const std::uint8_t* packet, std::size_t length) noexcept;

}  // namespace sctp_fw

#endif
