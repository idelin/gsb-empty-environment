#ifndef VHDX_AUDIT_CRC32C_HPP
#define VHDX_AUDIT_CRC32C_HPP

#include <cstddef>
#include <cstdint>

namespace vhdx_audit {

// CRC-32C (Castagnoli, reflected polynomial 0x82F63B78), the checksum used by
// every VHDX metadata structure. The VHDX spec computes the checksum over a
// whole structure block with its Checksum field temporarily zeroed.
std::uint32_t crc32c(const std::uint8_t* data, std::size_t length) noexcept;

// Convenience overload for contiguous byte containers.
template <typename Container>
std::uint32_t crc32c(const Container& bytes) noexcept {
    return crc32c(bytes.data(), bytes.size());
}

}  // namespace vhdx_audit

#endif  // VHDX_AUDIT_CRC32C_HPP
