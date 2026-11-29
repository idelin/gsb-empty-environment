#pragma once

#include <cstddef>
#include <cstdint>

namespace ext4_htree_audit {

// Standard Castagnoli CRC32C (reflected polynomial 0x82f63b78), including
// the conventional initial and final XOR with 0xffffffff.
[[nodiscard]] std::uint32_t crc32c(const std::uint8_t* data,
                                   std::size_t size) noexcept;

// ext4's metadata-checksum convention: start with `initial`, process bytes
// with the reflected Castagnoli polynomial, and do not apply a final XOR.
[[nodiscard]] std::uint32_t crc32c_ext4(std::uint32_t initial,
                                        const std::uint8_t* data,
                                        std::size_t size) noexcept;

}  // namespace ext4_htree_audit
