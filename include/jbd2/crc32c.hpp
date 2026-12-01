// SPDX-License-Identifier: MIT
//
// Pure C++17 CRC-32C (Castagnoli, polynomial 0x1EDC6F41 / reflected
// 0x82F63B78) implementation used by the JBD2 raw-log verifier.
//
// The JBD2 on-disk checksums use the same *raw streaming* convention as the
// Linux kernel `crc32c()` library routine: the register is reflected and is
// chained directly, with an initial register value of 0xFFFFFFFF (the kernel
// passes ~0) and no final complement.  `crc32c_castagnoli()` below additionally
// applies the standard init/xor-out conventions and therefore matches the
// published CRC-32C check value for "123456789" (0xE3069283).
#ifndef JBD2_CRC32C_HPP
#define JBD2_CRC32C_HPP

#include <cstddef>
#include <cstdint>

namespace jbd2 {

// One raw reflected CRC-32C update step.  `crc` is the current register state
// (initialize with 0xFFFFFFFF for a fresh JBD2-style checksum).  The result
// can be fed straight back in as the next `crc`, which makes the routine
// composable over fragmented buffers (UUID seed -> sequence -> block data).
uint32_t crc32c_update_raw(uint32_t crc, const uint8_t* data, std::size_t length) noexcept;

// Standard one-shot CRC-32C Castagnoli checksum (init=0xFFFFFFFF,
// xorOut=0xFFFFFFFF).  Equivalent to crc32c_update_raw(0xFFFFFFFF, ...) ^
// 0xFFFFFFFF.
uint32_t crc32c_castagnoli(const uint8_t* data, std::size_t length) noexcept;

// Constant-time equality check for two 32-bit checksum values.  The comparison
// has no early exit and writes no branch on the secret bytes.
bool constant_time_equal_u32(uint32_t expected, uint32_t actual) noexcept;

// Constant-time comparison of `length` bytes.  Returns true only when all bytes
// match; execution time is independent of the first differing position.
bool constant_time_equal_bytes(const uint8_t* expected, const uint8_t* actual,
                               std::size_t length) noexcept;

} // namespace jbd2

#endif // JBD2_CRC32C_HPP
