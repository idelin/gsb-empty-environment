#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sev_snp {

// Raw architectural sizes (AMD64 APM Volume 2, "Reverse Map Table").
constexpr std::size_t kRmpEntrySize = 16U;      // one RMP entry is 128 bits
constexpr std::size_t kPageSize4K = 4096U;      // 4 KiB base page
constexpr std::size_t kPageSize2M = 2U * 1024U * 1024U;
constexpr std::size_t kSubpagesPer2M = kPageSize2M / kPageSize4K; // 512
constexpr std::size_t kVmplCount = 4U;          // VMPL0 (highest) .. VMPL3

// Encoded value of RMP entry field PageSize.
enum class RmpPageSize : std::uint8_t {
    k4K = 0,
    k2M = 1,
};

// VMPL permission byte (RMP entry high qword bits 8..11).
struct VmplPermissions {
    bool read = false;       // bit 0
    bool write = false;      // bit 1
    bool execute = false;    // bit 2
    bool sss = false;        // bit 3, Supervisor Shadow Stack
    bool reserved_4_7 = false; // bits 4..7 must be zero

    constexpr bool empty() const noexcept {
        return !read && !write && !execute && !sss && !reserved_4_7;
    }
};

// Decoded 128-bit RMP entry (AMD64 APM Vol.2 head/4K format). GPA is
// exposed as a full byte address; the hardware stores GPA[51:12] in
// low-qword bits 18..57, so the low 12 bits are always zero here.
struct RmpEntry {
    bool assigned = false;                  // low bit 0
    RmpPageSize page_size = RmpPageSize::k4K; // low bit 1
    bool immutable = false;                 // low bit 2
    std::uint64_t gpa = 0;                  // low bits 18..57 (GPA[51:12])
    std::uint32_t asid = 0;                 // low 58..63 + high 0..17
    bool vmsa = false;                      // high bit 18
    bool validated = false;                 // high bit 19
    bool reserved_bits_present = false;     // any architecturally reserved bit set
    VmplPermissions vmpl[kVmplCount]{};     // high bytes 3..6 (bits 24..55)
};

enum class ViolationCode : std::uint8_t {
    kReservedBits = 0,
    kLargePageUnaligned,
    kSubpageTampered,
    kSmashedInheritance,
    kGpaAlignment,
    kInvalidEntry,
    kAliasAsidGpa,
    kCrossAsidSharing,
    kVmplInversion,
    kImmutableWritable,
    kImmutableReassigned,
    kGuestMappingMismatch,
};

struct Violation {
    ViolationCode code;
    std::size_t entry_index; // index into the RMP array; SIZE_MAX if N/A
    std::uint64_t spa;       // conflicting system physical address, 0 if N/A
    std::uint64_t gpa;       // conflicting guest physical address, 0 if N/A
    std::uint32_t asid;      // conflicting ASID, 0 if N/A
    std::string detail;
};

// Optional externally managed guest page-table mapping (hypervisor view),
// expressed at 4 KiB granularity. `base_gpa` is 4 KiB aligned; `frame_count`
// contiguous 4 KiB frames are owned by `asid`.
struct GuestMapping {
    std::uint32_t asid;
    std::uint64_t base_gpa;
    std::size_t frame_count;
};

struct VerifyConfig {
    // When true, every assigned frame must also exist in the guest mappings
    // and its ASID must match the hypervisor page-table owner.
    bool cross_check_guest_mappings = false;
};

struct VerifyReport {
    std::vector<Violation> violations;
    std::size_t assigned_frames = 0;
    std::size_t large_page_groups = 0;
    std::size_t smashed_groups = 0;

    bool ok() const noexcept { return violations.empty(); }
    std::size_t count(ViolationCode code) const noexcept;
    const Violation* find_first(ViolationCode code) const noexcept;
};

// Decode one raw little-endian 128-bit RMP entry.
RmpEntry parse_entry(const std::uint8_t raw[kRmpEntrySize]);

// Encode one entry back into raw little-endian form (mainly for tests and
// synthetic RMP arrays). Reserved fields are always written as zero.
void encode_entry(const RmpEntry& entry, std::uint8_t out[kRmpEntrySize]);

// Verify an RMP array of `entry_count` 16-byte entries. `rmp_base_spa` is the
// system physical address covered by entry 0 and must be 2 MiB aligned.
VerifyReport verify_rmp(const std::uint8_t* rmp,
                        std::size_t entry_count,
                        std::uint64_t rmp_base_spa = 0,
                        const VerifyConfig& config = VerifyConfig{});

// As above, additionally cross-checking the multi-tenant ASID page table view.
VerifyReport verify_rmp(const std::uint8_t* rmp,
                        std::size_t entry_count,
                        const std::vector<GuestMapping>& guest_mappings,
                        std::uint64_t rmp_base_spa = 0,
                        const VerifyConfig& config = VerifyConfig{});

const char* violation_name(ViolationCode code) noexcept;

} // namespace sev_snp
