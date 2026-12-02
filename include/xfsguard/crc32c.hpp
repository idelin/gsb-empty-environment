// SPDX-License-Identifier: MIT
//
// crc32c.hpp - CRC-32C (Castagnoli) used by every XFS v5 metadata block.
//
// XFS stores the canonical CRC-32C checksum (poly 0x1EDC6F41 normal /
// 0x82F63B78 reflected, init and xor-out 0xFFFFFFFF) of the block with the
// 4-byte checksum field itself set to zero.  The known check value for the
// ASCII string "123456789" is 0xE3069283.

#pragma once

#include <cstddef>
#include <cstdint>

namespace xfsguard {

// One-shot canonical CRC-32C over [data, data + length).
uint32_t crc32c(const uint8_t* data, size_t length);

// Streaming reflected-table update.  `registerValue` is the raw internal
// CRC register (canonical starts at 0xFFFFFFFF); the returned value is the
// raw register, not yet xor-ed with 0xFFFFFFFF.
uint32_t crc32cUpdateRaw(uint32_t registerValue, const uint8_t* data,
                         size_t length);

// CRC-32C of a block where the 4 bytes at [crcOffset, crcOffset + 4) are
// treated as zero (the XFS "zero the checksum field before computing"
// rule).  Requires crcOffset + 4 <= blockLength.
uint32_t crc32cZeroedField(const uint8_t* block, size_t blockLength,
                           size_t crcOffset);

// Verify a big-endian CRC-32C stored at crcOffset against the recomputed
// zeroed-field checksum.  Returns false on any bounds violation or mismatch.
bool crc32cVerifyBe(const uint8_t* block, size_t blockLength,
                    size_t crcOffset);

} // namespace xfsguard
