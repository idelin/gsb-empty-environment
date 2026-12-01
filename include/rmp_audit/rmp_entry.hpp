#pragma once

#include "rmp_error.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace rmp_audit {

// The canonical RMP entry is exactly 16 bytes, indexed by host PFN.
inline constexpr std::size_t kRmpEntryWireSize = 16;
inline constexpr std::uint64_t kPageSize4KiB = 4096ULL;
inline constexpr std::uint64_t kPageSize2MiB = 2ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t k4kFramesPer2m = kPageSize2MiB / kPageSize4KiB;  // 512
inline constexpr std::uint8_t kVmplCount = 4;

// Each VMPL owns a 4-bit permission nibble. Bits [2:0] are defined
// (read/write/execute); bit 3 is reserved and must read as zero.
inline constexpr std::uint8_t kVmplPermRead = 0x1U;
inline constexpr std::uint8_t kVmplPermWrite = 0x2U;
inline constexpr std::uint8_t kVmplPermExec = 0x4U;
inline constexpr std::uint8_t kVmplPermDefinedMask = 0x7U;

static_assert(kRmpEntryWireSize == 16, "RMP entry wire layout is 16 bytes");
static_assert(k4kFramesPer2m == 512, "2 MiB holds 512 4 KiB frames");

// PageSize encoding stored in bits [2:1] of the flags byte.
enum class PageSizeKind : std::uint8_t {
    Page4K = 0,
    Page2M = 1,
};

// Decoded, host-native representation of one RMP entry. `pfn` is the RMP
// table index (the host physical frame number); it is implicit in the table
// position and therefore is not part of the 16 wire bytes.
struct RmpEntry {
    std::uint64_t pfn = 0;
    std::uint64_t gpa = 0;
    std::uint32_t asid = 0;
    PageSizeKind page_size = PageSizeKind::Page4K;
    bool assigned = false;
    bool immutable = false;
    bool validated = false;
    std::uint8_t vmpl_perm[kVmplCount] = {0, 0, 0, 0};
};

using RmpEntryWire = std::array<std::uint8_t, kRmpEntryWireSize>;

// Canonical little-endian 16-byte layout audited by this module:
//
//   offset 0       u8  flags
//                    bit 0     Assigned (A)
//                    bits[2:1] PageSize (PS): 0b00 = 4 KiB, 0b01 = 2 MiB
//                    bit 3     Immutable (I)
//                    bit 4     Validated (V)
//                    bits[7:5] reserved, must be zero
//   offset 1       u8  VMPL0 permission nibble in bits[3:0],
//                      VMPL1 permission nibble in bits[7:4]
//   offset 2       u8  VMPL2 permission nibble in bits[3:0],
//                      VMPL3 permission nibble in bits[7:4]
//   offset 3       u8  reserved, must be zero
//   offset 4..7    u32 LE ASID
//   offset 8..15   u64 LE GPA
//
// The layout mirrors the conceptual AMD SEV-SNP RMP entry (attribute flags,
// owner ASID, guest physical address and the per-VMPL permission matrix).

// Structural validation of a logical entry: ASID validity for assigned pages,
// GPA/PFN alignment and reserved permission bits.
AuditResult validate_entry_shape(const RmpEntry& entry);

// Parse one raw 16-byte slot at table index `pfn`. Performs every wire-level
// check (length, reserved bits, PageSize encoding, alignment). On success
// `out` is fully populated; on failure `out` is untouched.
AuditResult decode_rmp_entry(const std::uint8_t* bytes, std::size_t length,
                             std::uint64_t pfn, RmpEntry& out);
AuditResult decode_rmp_entry(const RmpEntryWire& wire, std::uint64_t pfn,
                             RmpEntry& out);

// Serialize a logical entry to the canonical wire layout. Fails if the logical
// entry itself is structurally invalid (e.g. bad alignment).
AuditResult encode_rmp_entry(const RmpEntry& entry, RmpEntryWire& out);

bool is_2m_pfn_aligned(std::uint64_t pfn) noexcept;
bool is_2m_gpa_aligned(std::uint64_t gpa) noexcept;

}  // namespace rmp_audit
