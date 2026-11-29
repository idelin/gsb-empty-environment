#ifndef MPK_AUDIT_TYPES_HPP
#define MPK_AUDIT_TYPES_HPP

#include <cstddef>
#include <cstdint>

namespace mpk_audit {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// Standard x86-64 page geometry.
inline constexpr std::size_t kPageSize = 4096;
inline constexpr unsigned kPageShift = 12;
inline constexpr unsigned kPtePfnMask = 51; // PFN occupies bits 12..51.
inline constexpr int kPkeyCount = 16;       // PKEY field spans 4 bits.

// Page-table entry (PTE) architectural bit positions.
inline constexpr unsigned kPtePresent = 0;
inline constexpr unsigned kPteReadWrite = 1;
inline constexpr unsigned kPteUserSupervisor = 2;
inline constexpr unsigned kPtePageSize = 7;
inline constexpr unsigned kPtePkeyLow = 59;
inline constexpr unsigned kPtePkeyHigh = 62;
inline constexpr unsigned kPteNoExecute = 63;

// Privilege mode used when computing effective permissions. PKRU only
// constrains user-mode data accesses, so the mode changes the verdict.
enum class PrivilegeMode {
  kUser = 0,
  kKernel = 1,
};

// A half-open virtual-address interval [start, end).
struct AddressRange {
  u64 start = 0;
  u64 end = 0;

  constexpr bool contains(u64 address) const noexcept {
    return address >= start && address < end;
  }
};

// Loads eight bytes in little-endian order regardless of host endianness.
inline u64 loadLe64(const u8* bytes) noexcept {
  u64 value = 0;
  for (unsigned i = 0; i < 8; ++i) {
    value |= static_cast<u64>(bytes[i]) << (i * 8U);
  }
  return value;
}

// Loads four bytes in little-endian order regardless of host endianness.
inline u32 loadLe32(const u8* bytes) noexcept {
  u32 value = 0;
  for (unsigned i = 0; i < 4; ++i) {
    value |= static_cast<u32>(bytes[i]) << (i * 8U);
  }
  return value;
}

} // namespace mpk_audit

#endif // MPK_AUDIT_TYPES_HPP
