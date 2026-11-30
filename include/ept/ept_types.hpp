#ifndef EPT_EPT_TYPES_HPP
#define EPT_EPT_TYPES_HPP

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ept {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

constexpr u64 kPage4K = 4096ull;
constexpr u64 kPage2M = 2ull * 1024ull * 1024ull;
constexpr u64 kPage1G = 1024ull * 1024ull * 1024ull;
constexpr u64 kEntriesPerTable = 512ull;

// Intel SDM Vol. 3C, Section 29.3: 64-bit EPT paging-structure entry.
// The same layout is shared by PML4E/PDPTE/PDE/PTE.  PS is defined for
// PDPTE (1 GiB) and PDE (2 MiB) leaves, and is reserved in PML4E.
namespace bit {

constexpr u64 Read = 1ull << 0;
constexpr u64 Write = 1ull << 1;
constexpr u64 Execute = 1ull << 2;
constexpr unsigned EmtShift = 3;
constexpr u64 EmtMask = 0x7ull << EmtShift;
constexpr u64 IgnorePat = 1ull << 6;
constexpr u64 PageSize = 1ull << 7;
constexpr u64 Accessed = 1ull << 8;
constexpr u64 Dirty = 1ull << 9;
constexpr u64 ExecuteUser = 1ull << 10;

constexpr unsigned PhysShift = 12;

// Physical-address fields.  Bits below the leaf granularity are reserved in
// huge-page entries and must be zero.
constexpr u64 PhysMask4K = 0x000FFFFFFFFFF000ull;  // bits 51:12
constexpr u64 PhysMask2M = 0x000FFFFFFFE00000ull;  // bits 51:21
constexpr u64 PhysMask1G = 0x000FFFFFC0000000ull;  // bits 51:30

constexpr u64 ReservedLow2M = 0x00000000001FF000ull;  // bits 20:12
constexpr u64 ReservedLow1G = 0x000000003FFFF000ull;  // bits 29:12

// Bits 62:52 are ignored by hardware in EPT entries.  They are kept in a
// mask so a platform policy can require them to be zero
// (strict_high_ignored_bits).  Bit 63 is Suppress #VE.
constexpr u64 IgnoredHighMask = 0x7FF0000000000000ull;  // bits 62:52
constexpr u64 SuppressVe = 1ull << 63;

// Short SDM-style aliases.
constexpr u64 R = Read;
constexpr u64 W = Write;
constexpr u64 X = Execute;
constexpr u64 XU = ExecuteUser;
constexpr u64 IPAT = IgnorePat;
constexpr u64 PS = PageSize;
constexpr u64 A = Accessed;
constexpr u64 D = Dirty;

}  // namespace bit

constexpr u64 page_size_for_level(unsigned level) {
  return level == 3u ? kPage1G : (level == 2u ? kPage2M : kPage4K);
}

constexpr u64 page_shift_for_level(unsigned level) {
  return level == 3u ? 30u : (level == 2u ? 21u : 12u);
}

constexpr u64 phys_mask_for_level(unsigned level) {
  return level == 3u ? bit::PhysMask1G
                     : (level == 2u ? bit::PhysMask2M : bit::PhysMask4K);
}

constexpr unsigned level_for_page_size(u64 size) {
  return size == kPage1G ? 3u : (size == kPage2M ? 2u : 1u);
}

constexpr bool is_valid_emt(unsigned value) {
  return value == 0u || value == 1u || value == 4u || value == 5u ||
         value == 6u;
}

enum class MemoryType : u8 {
  UC = 0,
  WC = 1,
  WT = 4,
  WP = 5,
  WB = 6,
};

inline const char* to_string(MemoryType mt) {
  switch (mt) {
    case MemoryType::UC:
      return "UC";
    case MemoryType::WC:
      return "WC";
    case MemoryType::WT:
      return "WT";
    case MemoryType::WP:
      return "WP";
    case MemoryType::WB:
      return "WB";
  }
  return "INVALID";
}

inline std::optional<MemoryType> memory_type_from_bits(unsigned value) {
  if (!is_valid_emt(value)) {
    return std::nullopt;
  }
  return static_cast<MemoryType>(value);
}

struct Permissions {
  bool read = false;
  bool write = false;
  bool execute = false;
  // XU is meaningful only when mode-based execute control for EPT is enabled.
  // With MBEC disabled, X alone grants execute access in both CPU modes.
  bool execute_user = true;

  static constexpr Permissions none() { return Permissions{}; }
  static constexpr Permissions ro() {
    return Permissions{true, false, false, true};
  }
  static constexpr Permissions rw() {
    return Permissions{true, true, false, true};
  }
  static constexpr Permissions rx() {
    return Permissions{true, false, true, true};
  }
  static constexpr Permissions rwx() {
    return Permissions{true, true, true, true};
  }
  static constexpr Permissions rx_supervisor() {
    return Permissions{true, false, true, false};
  }
};

inline bool operator==(const Permissions& a, const Permissions& b) {
  return a.read == b.read && a.write == b.write &&
         a.execute == b.execute && a.execute_user == b.execute_user;
}

inline bool operator!=(const Permissions& a, const Permissions& b) {
  return !(a == b);
}

// Returns true when every permission granted by `required` is also granted
// by `available`.
inline bool covers(const Permissions& available, const Permissions& required) {
  if (required.read && !available.read) {
    return false;
  }
  if (required.write && !available.write) {
    return false;
  }
  if (required.execute) {
    if (!available.execute) {
      return false;
    }
    if (!available.execute_user && required.execute_user) {
      return false;
    }
  }
  return true;
}

inline u64 permission_bits(const Permissions& perms) {
  u64 bits = 0;
  if (perms.read) {
    bits |= bit::Read;
  }
  if (perms.write) {
    bits |= bit::Write;
  }
  if (perms.execute) {
    bits |= bit::Execute;
    // XU is ignored when MBEC is disabled, but retaining it preserves the
    // software intent across split/inherit and later feature changes.
    if (perms.execute_user) {
      bits |= bit::ExecuteUser;
    }
  }
  return bits;
}

inline Permissions permissions_from_entry(u64 entry, bool mbec_enabled) {
  Permissions p;
  p.read = (entry & bit::Read) != 0;
  p.write = (entry & bit::Write) != 0;
  p.execute = (entry & bit::Execute) != 0;
  p.execute_user =
      !mbec_enabled || ((entry & bit::ExecuteUser) != 0);
  return p;
}

inline unsigned entry_emt(u64 entry) {
  return static_cast<unsigned>((entry & bit::EmtMask) >> bit::EmtShift);
}

inline bool entry_has_ps(u64 entry) { return (entry & bit::PageSize) != 0; }

enum class Access : u8 {
  None = 0,
  Read = 1,
  Write = 2,
  Execute = 4,
};

constexpr Access operator|(Access a, Access b) {
  return static_cast<Access>(static_cast<u8>(a) | static_cast<u8>(b));
}

constexpr Access operator&(Access a, Access b) {
  return static_cast<Access>(static_cast<u8>(a) & static_cast<u8>(b));
}

constexpr bool has_access(Access set, Access flag) {
  return (static_cast<u8>(set) & static_cast<u8>(flag)) != 0u;
}

enum class CpuMode : u8 {
  Supervisor = 0,
  User = 1,
};

enum class EptStatus : u8 {
  Ok = 0,
  Violation = 1,
  Misconfig = 2,
};

inline const char* to_string(EptStatus s) {
  switch (s) {
    case EptStatus::Ok:
      return "OK";
    case EptStatus::Violation:
      return "EPT_VIOLATION";
    case EptStatus::Misconfig:
      return "EPT_MISCONFIG";
  }
  return "UNKNOWN";
}

enum class EptViolationReason : u8 {
  None = 0,
  NotPresent,
  ReadDenied,
  WriteDenied,
  ExecuteDenied,
  UserExecuteDenied,
  GpaOutOfRange,
};

inline const char* to_string(EptViolationReason r) {
  switch (r) {
    case EptViolationReason::None:
      return "none";
    case EptViolationReason::NotPresent:
      return "not-present";
    case EptViolationReason::ReadDenied:
      return "read-denied";
    case EptViolationReason::WriteDenied:
      return "write-denied";
    case EptViolationReason::ExecuteDenied:
      return "execute-denied";
    case EptViolationReason::UserExecuteDenied:
      return "user-execute-denied";
    case EptViolationReason::GpaOutOfRange:
      return "gpa-out-of-range";
  }
  return "unknown";
}

enum class EptMisconfigReason : u8 {
  None = 0,
  WriteOnlyEntry,
  PsInPml4e,
  UnsupportedOneGigPage,
  ReservedBitHugePage,
  InvalidMemoryType,
  PhysicalAddressOutOfRange,
  InvalidTablePointer,
  ReservedHighBits,
};

inline const char* to_string(EptMisconfigReason r) {
  switch (r) {
    case EptMisconfigReason::None:
      return "none";
    case EptMisconfigReason::WriteOnlyEntry:
      return "write-only-entry";
    case EptMisconfigReason::PsInPml4e:
      return "ps-in-pml4e";
    case EptMisconfigReason::UnsupportedOneGigPage:
      return "unsupported-1g-page";
    case EptMisconfigReason::ReservedBitHugePage:
      return "reserved-bit-huge-page";
    case EptMisconfigReason::InvalidMemoryType:
      return "invalid-emt";
    case EptMisconfigReason::PhysicalAddressOutOfRange:
      return "physical-address-out-of-range";
    case EptMisconfigReason::InvalidTablePointer:
      return "invalid-table-pointer";
    case EptMisconfigReason::ReservedHighBits:
      return "reserved-high-bits";
  }
  return "unknown";
}

struct WalkResult {
  EptStatus status = EptStatus::Ok;
  EptViolationReason violation = EptViolationReason::None;
  EptMisconfigReason misconfig = EptMisconfigReason::None;
  u64 gpa = 0;
  u64 hpa = 0;
  u64 page_size = 0;
  u64 leaf_entry = 0;
  unsigned level = 0;
  unsigned misconfig_level = 0;
  u8 denied = 0;
  Permissions effective{};
  bool accessed = false;
  bool dirty = false;

  bool ok() const { return status == EptStatus::Ok; }
  bool violation_is(EptViolationReason r) const {
    return status == EptStatus::Violation && violation == r;
  }
  bool misconfig_is(EptMisconfigReason r) const {
    return status == EptStatus::Misconfig && misconfig == r;
  }
};

struct GpaRange {
  u64 gpa = 0;
  u64 size = 0;

  u64 end() const { return gpa + size; }
  bool empty() const { return size == 0; }
  bool contains(u64 address) const {
    return address >= gpa && address - gpa < size;
  }
  bool overlaps(const GpaRange& other) const {
    return size != 0 && other.size != 0 && gpa < other.end() &&
           other.gpa < end();
  }
};

inline void sort_and_merge_ranges(std::vector<GpaRange>& ranges) {
  if (ranges.empty()) {
    return;
  }
  std::sort(ranges.begin(), ranges.end(),
            [](const GpaRange& a, const GpaRange& b) {
              return a.gpa < b.gpa;
            });
  std::vector<GpaRange> merged;
  merged.reserve(ranges.size());
  for (const GpaRange& r : ranges) {
    if (r.size == 0) {
      continue;
    }
    if (merged.empty()) {
      merged.push_back(r);
      continue;
    }
    GpaRange& last = merged.back();
    const u64 last_end = last.end();
    if (r.gpa <= last_end) {
      const u64 r_end = r.end();
      if (r_end > last_end) {
        last.size = r_end - last.gpa;
      }
    } else {
      merged.push_back(r);
    }
  }
  ranges.swap(merged);
}

enum class InveptScope : u8 {
  None = 0,
  SingleContext = 1,
  Global = 2,
};

// INVEPT has no GPA operand: single-context invalidates every cached
// translation for one EPTP, global invalidates all EPTPs on the logical
// processor.  `ranges` is audit metadata that records the exact GPA extents
// whose EPT entries were modified, so a caller can verify minimality and
// replay the plan against every vCPU TLB.
struct InvalidationPlan {
  InveptScope scope = InveptScope::None;
  u64 eptp = 0;
  std::vector<GpaRange> ranges;

  bool required() const { return scope != InveptScope::None; }
  bool global() const { return scope == InveptScope::Global; }

  void add_single(u64 context, u64 gpa, u64 size) {
    if (size == 0) {
      return;
    }
    if (scope == InveptScope::Global) {
      return;
    }
    if (scope == InveptScope::None) {
      scope = InveptScope::SingleContext;
      eptp = context;
    } else if (eptp != context) {
      // A single plan represents one EPTP.  Mixing contexts is necessarily
      // resolved with the conservative global form.
      scope = InveptScope::Global;
      ranges.clear();
      return;
    }
    ranges.push_back(GpaRange{gpa, size});
  }

  void add_global() {
    scope = InveptScope::Global;
    ranges.clear();
  }

  void merge(const InvalidationPlan& other) {
    if (other.scope == InveptScope::None) {
      return;
    }
    if (other.scope == InveptScope::Global) {
      add_global();
      return;
    }
    if (scope == InveptScope::Global) {
      return;
    }
    if (scope == InveptScope::None) {
      scope = InveptScope::SingleContext;
      eptp = other.eptp;
    } else if (eptp != other.eptp) {
      add_global();
      return;
    }
    ranges.insert(ranges.end(), other.ranges.begin(), other.ranges.end());
  }

  void normalize() { sort_and_merge_ranges(ranges); }
};

enum class MapStatus : u8 {
  Ok = 0,
  InvalidArgument,
  Misaligned,
  OutOfRange,
  CorruptTree,
};

inline const char* to_string(MapStatus s) {
  switch (s) {
    case MapStatus::Ok:
      return "ok";
    case MapStatus::InvalidArgument:
      return "invalid-argument";
    case MapStatus::Misaligned:
      return "misaligned";
    case MapStatus::OutOfRange:
      return "out-of-range";
    case MapStatus::CorruptTree:
      return "corrupt-tree";
  }
  return "unknown";
}

struct Mapping {
  u64 gpa = 0;
  u64 hpa = 0;
  u64 size = 0;
  unsigned level = 0;
};

struct MapResult {
  MapStatus status = MapStatus::Ok;
  std::vector<Mapping> mappings;
  InvalidationPlan plan;

  bool ok() const { return status == MapStatus::Ok; }
};

enum class SplitStatus : u8 {
  Ok = 0,
  NotMapped,
  AlreadySmall,
  InvalidLevel,
  Misconfig,
  InvalidArgument,
};

struct SplitResult {
  SplitStatus status = SplitStatus::Ok;
  bool changed = false;
  unsigned from_level = 0;
  unsigned to_level = 0;
  InvalidationPlan plan;

  bool ok() const {
    return status == SplitStatus::Ok || status == SplitStatus::AlreadySmall;
  }
};

enum class ChangeStatus : u8 {
  Ok = 0,
  InvalidArgument,
  Misaligned,
  OutOfRange,
  Misconfig,
  CorruptTree,
};

struct ChangeResult {
  ChangeStatus status = ChangeStatus::Ok;
  InvalidationPlan plan;
  std::vector<GpaRange> changed_ranges;

  bool ok() const { return status == ChangeStatus::Ok; }
};

enum class DirtyMode : u8 {
  SoftwareWriteProtect = 0,
  HardwareDirtyBit = 1,
};

struct HarvestResult {
  EptStatus status = EptStatus::Ok;
  ChangeStatus request_status = ChangeStatus::Ok;
  std::vector<GpaRange> dirty_ranges;
  std::vector<u64> dirty_pages;
  InvalidationPlan plan;

  bool good() const { return request_status == ChangeStatus::Ok; }
  bool empty() const { return dirty_pages.empty(); }
};

struct EptConfig {
  // 4-level EPT uses at most 48 guest-physical bits and 52 physical bits.
  unsigned max_phy_addr_bits = 52;
  unsigned max_gpa_bits = 48;
  bool one_gb_pages_supported = true;
  bool ad_enabled = false;
  bool mbec_enabled = false;
  // Hardware ignores bits 62:52 in EPT entries.  Platforms that require
  // software to keep them zero can turn this policy on.
  bool strict_high_ignored_bits = false;
  u64 eptp = 0;
  // map_range emits IPAT=1 by default so the supplied EMT is authoritative.
  // Set false when the guest PAT must participate in the memory type.
  bool map_ignore_pat = true;
};

inline u64 generate_eptp() {
  static std::atomic<u64> next{0x1000};
  return next.fetch_add(0x1000, std::memory_order_relaxed);
}

}  // namespace ept

#endif  // EPT_EPT_TYPES_HPP
