// SPDX-License-Identifier: MIT
//
// ept_verifier: a dependency-free C++17 library that statically audits raw
// Intel Extended Page Table (EPT) pages before a VMM commits an EPT update.
//
// The library parses 64-bit EPT entries for the PML5 / PML4 / PDPT / PD / PT
// hierarchy (Intel SDM Vol. 3C, Chapter 28), expands every 4 KiB / 2 MiB /
// 1 GiB leaf mapping, and reports:
//   * entry encoding violations (R=0,W=1, reserved bits, memory types,
//     large-page alignment, ...);
//   * host-physical-address alias / overlap conflicts across tenants;
//   * exposure of host reserved memory and PCIe/MMIO sensitive ranges
//     (Local APIC / IOAPIC / VT-d IOMMU register pages, ...);
//   * MBEC / W^X policy violations and SPP (Sub-Page Write Permission)
//     mask preconditions.
//
// The library never performs I/O and never throws across the audit boundary;
// every detected problem is returned as an `Issue` in an `AuditReport`.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace eptv {

// ---------------------------------------------------------------------------
// Architectural constants
// ---------------------------------------------------------------------------

inline constexpr std::uint64_t kPageSize4K = 0x00001000ULL;
inline constexpr std::uint64_t kPageSize2M = 0x00200000ULL;
inline constexpr std::uint64_t kPageSize1G = 0x40000000ULL;

inline constexpr std::size_t kTablePageBytes = 4096;
inline constexpr std::size_t kEntriesPerPage = 512;
inline constexpr std::size_t kSppMaskBytes = 128;

// EPT entry bit positions (Intel SDM Vol. 3C, Table 28-6 and friends).
inline constexpr std::uint64_t kBitR = 1ULL << 0;    // Read access
inline constexpr std::uint64_t kBitW = 1ULL << 1;    // Write access
inline constexpr std::uint64_t kBitX = 1ULL << 2;    // Execute (supervisor when MBEC on)
inline constexpr std::uint64_t kBitIpAt = 1ULL << 6;  // Ignore PAT
inline constexpr std::uint64_t kBitPs = 1ULL << 7;    // Page Size (2 MiB at PD, 1 GiB at PDPT)
inline constexpr std::uint64_t kBitA = 1ULL << 8;    // Accessed
inline constexpr std::uint64_t kBitD = 1ULL << 9;     // Dirty
inline constexpr std::uint64_t kBitXu = 1ULL << 10;  // Execute for user mode (MBEC)
inline constexpr std::uint64_t kBitSpp = 1ULL << 61;  // Sub-Page Write Permission
inline constexpr std::uint64_t kBitSve = 1ULL << 63;  // Suppress #VE

// Canonical x86 host MMIO / reserved register page bases used by
// default_protected_ranges(). Platform firmware (ACPI MADT/DMAR) may place
// these elsewhere; VMMs should supply the exact ranges via PolicyConfig.
inline constexpr std::uint64_t kLocalApicBase = 0xFEE00000ULL;  // Local APIC
inline constexpr std::uint64_t kIoApicBase = 0xFEC00000ULL;     // I/O APIC
inline constexpr std::uint64_t kIntelVtdIommuBase = 0xFED90000ULL;  // VT-d DMAR CSR

// Legal raw EPT Memory Type encodings in the 3-bit field at bits 5:3.
enum class EptMemoryType : std::uint8_t {
  Uncacheable = 0,  // UC
  WriteCombining = 1,  // WC
  WriteBack = 6,    // WB
};

bool is_legal_memory_type(unsigned raw_value);
const char* memory_type_name(unsigned raw_value);

// EPT hierarchy levels. The numeric value is the conventional 1..5 level
// used by the walk (PT=1 ... PML4=4, PML5=5).
enum class Level : std::uint8_t {
  Pt = 1,
  Pd = 2,
  Pdpt = 3,
  Pml4 = 4,
  Pml5 = 5,
};

const char* level_name(Level level);

// Span (in bytes) covered by one entry at the given level. A PT entry covers
// 4 KiB, a PD entry 2 MiB (or a PT table when PS=0), a PDPT entry 1 GiB
// (or a PD table when PS=0), a PML4 entry 512 GiB and a PML5 entry 256 TiB.
std::uint64_t entry_span_bytes(Level level);

// ---------------------------------------------------------------------------
// Diagnostics
// ---------------------------------------------------------------------------

enum class IssueCode : int {
  None = 0,

  // Requirement 1: entry encoding.
  IllegalR0W1 = 100,             // R=0 together with W=1
  ReservedBitsSet = 101,         // a hardware-reserved/ignored-for-this-context bit is nonzero
  NonLeafMemoryTypeSet = 102,    // non-leaf entry carries a nonzero EPT memory type / IPAT
  InvalidLeafMemoryType = 103,   // leaf entry uses a reserved EPT memory type encoding
  PsInvalidAtLevel = 104,        // PS=1 at PML5/PML4 (only valid at PD/PDPT)
  LargePageMisaligned = 105,     // PS=1 large-page HPA base is not naturally aligned
  AddressOutOfRange = 106,       // decoded address exceeds the configured physical address width
  TruncatedPage = 107,           // raw page byte array is not exactly 4096 bytes
  PageUnavailable = 108,         // a referenced 4 KiB table page is not supplied by PageSource
  NullPageSource = 109,          // TenantEpt has no page source

  // Requirement 2: physical address space audit.
  ProtectedRangeMapped = 200,    // host reserved / PCIe MMIO range is reachable from EPT
  HpaAliasWxConflict = 201,      // same HPA frame aliased at two GPAs with W vs X rights
  HpaAliasRightsMismatch = 202,  // same HPA frame aliased at two GPAs with differing rights

  // Requirement 3: MBEC / W^X / SPP policy.
  KernelWritableExecutable = 300,   // leaf mapping has W=1 and X=1 (kernel W^X violation)
  UserWritableUserExecutable = 301, // leaf mapping has W=1 and XU=1 (user W^X violation)
  XuWithoutMbec = 302,              // XU set while the MBEC control is disabled (warning)
  SppOnUnsupportedEntry = 303,      // SPP set on a non-4 KiB-leaf / directory entry
  SppMaskOnWritablePage = 304,       // SPP 128-byte mask may only take effect with W=0
  SppMaskMissing = 305,             // SPP=1, W=0 but no mask provider returned a mask (warning)
};

const char* issue_code_name(IssueCode code);

enum class Severity : std::uint8_t { Error, Warning };

struct Issue {
  IssueCode code = IssueCode::None;
  Severity severity = Severity::Error;
  std::string code_name;
  std::string message;

  std::uint32_t tenant_id = 0;
  Level level = Level::Pml4;
  std::size_t entry_index = 0;
  std::uint64_t raw_entry = 0;
  std::uint64_t gpa = 0;  // GPA region start of the offending entry
  std::uint64_t hpa = 0;  // decoded host physical address involved
};

// ---------------------------------------------------------------------------
// Decoded entry view
// ---------------------------------------------------------------------------

struct EntryView {
  std::uint64_t raw = 0;
  bool r = false;
  bool w = false;
  bool x = false;
  bool xu = false;       // Mode-Based Execute Control, user-mode execute (bit 10)
  bool ipat = false;      // Ignore PAT (bit 6)
  bool ps = false;        // Page Size (bit 7)
  bool accessed = false;  // A (bit 8)
  bool dirty = false;     // D (bit 9)
  bool spp = false;       // Sub-Page Write Permission (bit 61)
  bool sve = false;       // Suppress #VE (bit 63)
  unsigned memory_type = 0;  // raw 3-bit EPT Memory Type field (bits 5:3)
  std::uint64_t address_field = 0;  // raw address bits at their original positions (bits 12..N-1)
  bool present = false;     // at least one of R/W/X is set (EPT has no Present bit)
};

// Decode one 64-bit EPT entry. `phys_addr_bits` is the host physical address
// width (the address field occupies bits [phys_addr_bits-1 : 12]).
EntryView decode_entry(std::uint64_t raw, Level level, unsigned phys_addr_bits = 52);

// ---------------------------------------------------------------------------
// Host physical memory ranges that must never be exposed to a tenant EPT
// ---------------------------------------------------------------------------

struct MemoryRange {
  std::uint64_t base = 0;
  std::uint64_t size = 0;
  std::string name;

  bool contains(std::uint64_t address) const;
  bool overlaps(std::uint64_t base, std::uint64_t size) const;
};

// Canonical x86 host sensitive ranges used when PolicyConfig::protected_ranges
// is left empty / default-constructed: Local APIC page (0xFEE00000), I/O APIC
// page (0xFEC00000) and the classic Intel VT-d / IOMMU register page
// (0xFED90000). VMMs should extend this list with platform-specific DMAR /
// reserved-memory ranges discovered from ACPI and the memory map.
std::vector<MemoryRange> default_protected_ranges();

// ---------------------------------------------------------------------------
// SPP 128-byte sub-page permission mask
// ---------------------------------------------------------------------------

// Audit-library model of the Sub-Page Permission Table mask associated with an
// SPP-enabled 4 KiB EPT leaf. The mask is exactly 128 bytes; byte `slot`
// (0..127) is the write-enable mask for the corresponding 32-byte sub-region
// of the 4 KiB page (`mask[slot] != 0` permits writes to that slot). The
// mask is only authoritative when the EPT entry has W=0; see IssueCode::
// SppMaskOnWritablePage.
struct SppMask {
  std::array<std::uint8_t, kSppMaskBytes> bytes{};

  bool allows_write(std::size_t slot) const;
  std::size_t writable_slot_count() const;
};

// Supplies SPP masks for SPP-enabled 4 KiB leaves, keyed by tenant id and the
// leaf GPA base (4 KiB aligned).
class SppMaskProvider {
 public:
  virtual ~SppMaskProvider();
  virtual bool get(std::uint32_t tenant_id, std::uint64_t gpa_4k_base,
                   SppMask& out) const = 0;
};

// Simple in-memory SPP mask provider.
class InMemorySppProvider : public SppMaskProvider {
 public:
  void set(std::uint32_t tenant_id, std::uint64_t gpa_4k_base,
           const SppMask& mask);
  bool get(std::uint32_t tenant_id, std::uint64_t gpa_4k_base,
           SppMask& out) const override;

 private:
  struct Key {
    std::uint32_t tenant_id;
    std::uint64_t gpa_base;
    bool operator<(const Key& other) const;
  };
  std::map<Key, SppMask> masks_;
};

// ---------------------------------------------------------------------------
// Raw 4 KiB EPT page supply
// ---------------------------------------------------------------------------

// Interface implemented by the VMM memory manager: given the host physical
// address of a 4 KiB EPT table page, return its raw 4096 bytes. Returning
// nullptr reports the page as unavailable (IssueCode::PageUnavailable).
class PageSource {
 public:
  virtual ~PageSource();
  virtual const std::array<std::uint8_t, kTablePageBytes>* page_at(
      std::uint64_t hpa) const = 0;
};

// PageSource backed by an in-memory map of HPA -> raw 4 KiB page. This is the
// convenient adapter for offline parsing of captured EPT page arrays and for
// unit tests.
class MemoryPageSource : public PageSource {
 public:
  // Copies `length` bytes from `data`; succeeds only when length == 4096.
  bool add_page(std::uint64_t hpa, const std::uint8_t* data,
                std::size_t length);
  bool add_page(std::uint64_t hpa,
                const std::array<std::uint8_t, kTablePageBytes>& page);

  const std::array<std::uint8_t, kTablePageBytes>* page_at(
      std::uint64_t hpa) const override;
  bool has_page(std::uint64_t hpa) const;
  std::size_t page_count() const;

 private:
  std::map<std::uint64_t, std::array<std::uint8_t, kTablePageBytes>> pages_;
};

// Result of parsing a single raw 4 KiB page in isolation.
struct PageParseResult {
  bool length_valid = false;
  Level level = Level::Pml4;
  std::uint64_t page_hpa = 0;
  std::array<EntryView, kEntriesPerPage> entries{};
  std::vector<Issue> issues;

  bool has_code(IssueCode code) const;
  std::size_t count_code(IssueCode code) const;
  const Issue* first_issue(IssueCode code) const;
};

// Strictly parse one raw 4 KiB EPT page byte array as `level` and run all
// per-entry structural checks that do not require tree traversal. Never
// throws; a bad length produces a TruncatedPage issue and empty decoded views
// are still returned (zeroed).
PageParseResult parse_ept_page(const std::uint8_t* bytes, std::size_t length,
                               Level level, std::uint64_t page_hpa = 0,
                               unsigned phys_addr_bits = 52);

// ---------------------------------------------------------------------------
// Audit configuration and report
// ---------------------------------------------------------------------------

struct PolicyConfig {
  // Host physical address width supported by the platform (valid range 32..52).
  unsigned phys_addr_bits = 52;

  // Whether the VMCS "Mode-based execute control for EPT" control is enabled;
  // when false the XU bit is ignored by hardware and its use is flagged.
  bool mbec_enabled = true;

  // Individual check switches (all enabled by default for a strict pre-commit
  // gate).
  bool check_illegal_r0w1 = true;
  bool check_reserved_bits = true;
  bool check_memory_types = true;
  bool check_alignment = true;
  bool check_protected_ranges = true;
  bool check_alias_conflicts = true;
  // true: any differing rights on an HPA alias is an error; false: only the
  // W-vs-X W^X bypass pair is an error, other mismatches are warnings.
  bool reject_any_alias_rights_mismatch = true;
  bool check_kernel_wx = true;
  bool check_user_xu = true;
  bool check_spp_w0 = true;
  bool warn_missing_spp_mask = true;

  // Host ranges forbidden to tenant EPT. Defaults to APIC/IOAPIC/IOMMU pages.
  std::vector<MemoryRange> protected_ranges = default_protected_ranges();
};

// One expanded, structurally valid leaf mapping.
struct Mapping {
  std::uint32_t tenant_id = 0;
  Level leaf_level = Level::Pt;
  std::uint64_t gpa_base = 0;  // aligned GPA start of the mapping
  std::uint64_t hpa_base = 0;  // aligned HPA start of the mapped frame
  std::uint64_t size = kPageSize4K;  // kPageSize4K / kPageSize2M / kPageSize1G

  bool r = false;
  bool w = false;
  bool x = false;
  bool xu = false;
  bool ipat = false;
  bool accessed = false;
  bool dirty = false;
  bool spp = false;
  bool sve = false;
  unsigned memory_type = 0;
  std::uint64_t raw_entry = 0;
};

struct AuditReport {
  std::vector<Issue> issues;
  std::vector<Mapping> mappings;
  std::size_t pages_walked = 0;

  // True iff no Error-severity issue was found (warnings are allowed).
  bool ok() const;
  std::size_t count_code(IssueCode code) const;
  const Issue* first_issue(IssueCode code) const;
  bool has_code(IssueCode code) const;
  std::vector<const Issue*> all_with_code(IssueCode code) const;
};

// One tenant EPT tree. `root_hpa` is the HPA of the root table page
// (PML4 for classic 4-level EPT, PML5 for 5-level EPT); `pages` must supply
// the root page and every reachable descendant 4 KiB page.
struct TenantEpt {
  std::uint32_t tenant_id = 0;
  Level root_level = Level::Pml4;
  std::uint64_t root_hpa = 0;
  std::shared_ptr<PageSource> pages;
  std::shared_ptr<SppMaskProvider> spp;  // optional
};

// Audit a single tenant EPT tree (structural checks + its own alias audit).
AuditReport audit_tenant(const TenantEpt& tenant, const PolicyConfig& config);

// Audit several tenants together: all trees are expanded into one mapping set
// so same-tenant and cross-tenant HPA aliases are detected uniformly.
AuditReport audit_all(const std::vector<TenantEpt>& tenants,
                      const PolicyConfig& config);

}  // namespace eptv
