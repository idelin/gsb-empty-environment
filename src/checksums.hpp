#pragma once

#include <cstddef>
#include <cstdint>

namespace btrfs_guard::checksum {

// Standard CRC-32C (Castagnoli), reflected polynomial 0x82F63B78,
// init/final xor 0xFFFFFFFF. Matches the checksum used by Btrfs type 0.
std::uint32_t crc32c(const std::uint8_t* data, std::size_t length);

// FIPS 180-4 SHA-256. Writes exactly 32 bytes to digest.
void sha256(const std::uint8_t* data, std::size_t length,
            std::uint8_t digest[32]);

// Produce the 32-byte on-disk checksum field layout for a Btrfs checksum
// type: CRC32C is stored as a little-endian u32 in the first 4 bytes with
// the remaining bytes zeroed; SHA-256 fills all 32 bytes. Unsupported types
// yield an all-zero digest.
void computeDigest(std::uint16_t csum_type, const std::uint8_t* data,
                   std::size_t length, std::uint8_t digest[32]);

// Constant-time comparison of n bytes.
bool constantTimeEqual(const std::uint8_t* a, const std::uint8_t* b,
                       std::size_t length);

} // namespace btrfs_guard::checksum
