#ifndef MPK_AUDIT_PAGE_TABLE_HPP
#define MPK_AUDIT_PAGE_TABLE_HPP

#include <array>

#include "types.hpp"

namespace mpk_audit {

// ---------------------------------------------------------------------------
// Raw page-table-entry field accessors. All values are decoded from a
// little-endian 64-bit entry as defined by the x86-64 architecture.
// ---------------------------------------------------------------------------

inline bool ptePresent(u64 pte) noexcept {
  return (pte & (1ULL << kPtePresent)) != 0;
}

inline bool pteWritable(u64 pte) noexcept {
  return (pte & (1ULL << kPteReadWrite)) != 0;
}

inline bool pteUser(u64 pte) noexcept {
  return (pte & (1ULL << kPteUserSupervisor)) != 0;
}

inline bool ptePageSize(u64 pte) noexcept {
  return (pte & (1ULL << kPtePageSize)) != 0;
}

inline bool pteNoExecute(u64 pte) noexcept {
  return (pte & (1ULL << kPteNoExecute)) != 0;
}

// Extracts the 4-bit protection key (PKEY bits 62:59), range 0..15.
inline unsigned ptePkey(u64 pte) noexcept {
  return static_cast<unsigned>((pte >> kPtePkeyLow) & 0xFULL);
}

// Builds an entry's flag bits from the architectural permission fields.
inline u64 makePteFlags(bool present, bool writable, bool user, bool page_size,
                        unsigned pkey, bool no_execute) noexcept {
  u64 flags = 0;
  if (present) {
    flags |= 1ULL << kPtePresent;
  }
  if (writable) {
    flags |= 1ULL << kPteReadWrite;
  }
  if (user) {
    flags |= 1ULL << kPteUserSupervisor;
  }
  if (page_size) {
    flags |= 1ULL << kPtePageSize;
  }
  if (no_execute) {
    flags |= 1ULL << kPteNoExecute;
  }
  const unsigned clamped_key = pkey < static_cast<unsigned>(kPkeyCount)
                                   ? pkey
                                   : static_cast<unsigned>(kPkeyCount) - 1U;
  flags |= static_cast<u64>(clamped_key & 0xFU) << kPtePkeyLow;
  return flags;
}

// Physical address of a 4 KiB frame referenced by an entry.
inline u64 pteFrameAddress(u64 pte) noexcept {
  return pte & ((1ULL << 52) - (1ULL << kPageShift));
}

// ---------------------------------------------------------------------------
// PKRU register. Domain k stores AD_k at bit 2k (disable read+write) and
// WD_k at bit 2k+1 (disable write only). AD implies WD architecturally.
// ---------------------------------------------------------------------------

class Pkru {
public:
  constexpr Pkru() noexcept = default;
  constexpr explicit Pkru(u32 raw) noexcept : raw_(raw) {}

  constexpr u32 raw() const noexcept { return raw_; }

  constexpr bool accessDisabled(unsigned key) const noexcept {
    return key < static_cast<unsigned>(kPkeyCount) &&
           (raw_ & (1U << (2U * key))) != 0U;
  }

  constexpr bool writeDisabled(unsigned key) const noexcept {
    return key < static_cast<unsigned>(kPkeyCount) &&
           (raw_ & (1U << ((2U * key) + 1U))) != 0U;
  }

  void setAccessDisabled(unsigned key, bool disabled) noexcept {
    if (key < static_cast<unsigned>(kPkeyCount)) {
      raw_ = updateBit(raw_, 2U * key, disabled);
    }
  }

  void setWriteDisabled(unsigned key, bool disabled) noexcept {
    if (key < static_cast<unsigned>(kPkeyCount)) {
      raw_ = updateBit(raw_, (2U * key) + 1U, disabled);
    }
  }

  // A register that grants full access to every domain.
  static constexpr Pkru allowAll() noexcept { return Pkru(0U); }

  // A register that denies all data access to every domain.
  static constexpr Pkru denyAll() noexcept { return Pkru(0xFFFFFFFFU); }

private:
  static constexpr u32 updateBit(u32 value, unsigned bit, bool set) noexcept {
    const u32 mask = 1U << bit;
    return set ? (value | mask) : (value & ~mask);
  }

  u32 raw_ = 0;
};

// ---------------------------------------------------------------------------
// Page-table walker. A reader supplies entries by physical address, allowing
// the same engine to run over sparse in-memory models or external snapshots.
// ---------------------------------------------------------------------------

class IPageTableReader {
public:
  virtual ~IPageTableReader() = default;

  // Returns the architecturally-decoded entry at the given physical address.
  virtual u64 readPte(u64 physical_address) const = 0;
};

enum class TranslateStatus {
  kOk = 0,
  kNonCanonical = 1,
  kNotPresent = 2,
  kReserved = 3,
};

struct Translation {
  TranslateStatus status = TranslateStatus::kNotPresent;
  bool user = false;
  bool writable = false;
  bool executable = true; // NX defaults to clear until an entry sets it.
  unsigned pkey = 0;
  u64 virtual_address = 0;
  u64 physical_address = 0;
  u64 page_size = 0;
  unsigned levels_walked = 0;
};

struct WalkConfig {
  bool five_level = false;        // false: 4-level, true: 5-level (LA57).
  u64 cr3 = 0;                    // Physical address of the root table.
};

inline bool isCanonical(u64 virtual_address, bool five_level) noexcept {
  const unsigned sign_bit = five_level ? 56U : 47U;
  const u64 mask = ~((1ULL << sign_bit) - 1ULL);
  const u64 expected = (virtual_address & (1ULL << sign_bit)) ? mask : 0ULL;
  return (virtual_address & mask) == expected;
}

namespace detail {

inline unsigned vaIndex(u64 virtual_address, unsigned shift) noexcept {
  return static_cast<unsigned>((virtual_address >> shift) & 0x1FFULL);
}

inline std::array<unsigned, 5> levelShifts(bool five_level) noexcept {
  if (five_level) {
    return {48U, 39U, 30U, 21U, kPageShift};
  }
  return {0U, 39U, 30U, 21U, kPageShift};
}

} // namespace detail

// Walks the page tables and accumulates the full-path permissions.
inline Translation translate(const IPageTableReader& reader,
                             const WalkConfig& config,
                             u64 virtual_address) noexcept {
  Translation result;
  result.virtual_address = virtual_address;

  if (!isCanonical(virtual_address, config.five_level)) {
    result.status = TranslateStatus::kNonCanonical;
    return result;
  }

  const std::array<unsigned, 5> shifts = detail::levelShifts(config.five_level);
  const unsigned first = config.five_level ? 0U : 1U;
  // CR3 points at the table, ignoring its low flag bits.
  u64 table_physical = config.cr3 & ~((1ULL << kPageShift) - 1ULL);

  bool no_execute = false;
  bool writable = true; // R/W=0 anywhere on the path forces read-only.
  bool user = true;     // U/S=0 anywhere on the path forces supervisor.

  for (unsigned level = first; level < 5U; ++level) {
    const unsigned shift = shifts[level];
    const unsigned index = detail::vaIndex(virtual_address, shift);
    const u64 entry_address = table_physical + (static_cast<u64>(index) * 8ULL);
    const u64 entry = reader.readPte(entry_address);

    if (!ptePresent(entry)) {
      result.status = TranslateStatus::kNotPresent;
      return result;
    }

    no_execute = no_execute || pteNoExecute(entry);
    writable = writable && pteWritable(entry);
    user = user && pteUser(entry);

    const bool leaf = (level == 4U) || ptePageSize(entry);
    if (leaf) {
      const u64 page_size = 1ULL << shift;
      const u64 offset_mask = page_size - 1ULL;
      // Keep every PFN bit (12..50). For large pages bits 12..(shift-1) are
      // physical offset bits inside the big frame and must be preserved.
      const u64 frame_mask = (1ULL << kPtePfnMask) - 1ULL;
      result.status = TranslateStatus::kOk;
      result.user = user;
      result.writable = writable;
      result.executable = !no_execute;
      result.pkey = ptePkey(entry);
      result.page_size = page_size;
      result.physical_address =
          (entry & frame_mask & ~offset_mask) | (virtual_address & offset_mask);
      result.levels_walked = level - first + 1U;
      return result;
    }

    table_physical = entry & ((1ULL << 52) - (1ULL << kPageShift));
  }

  result.status = TranslateStatus::kReserved;
  return result;
}

struct EffectivePermissions {
  bool readable = false;
  bool writable = false;
  bool executable = false;
  bool pkru_applied = false; // True when PKRU governed a user data access.
};

// Combines a completed translation with a PKRU snapshot and the requesting
// privilege mode. Instruction fetch ignores PKRU; data access honors it.
inline EffectivePermissions
effectivePermissions(const Translation& translation, const Pkru& pkru,
                     PrivilegeMode mode) noexcept {
  EffectivePermissions perms;
  if (translation.status != TranslateStatus::kOk) {
    return perms;
  }

  if (mode == PrivilegeMode::kKernel) {
    // Supervisor accesses are not constrained by the user PKRU register.
    // Fetch depends only on NX; U/S does not block kernel execution.
    perms.readable = true;
    perms.writable = translation.writable;
    perms.executable = translation.executable;
    perms.pkru_applied = false;
    return perms;
  }

  // User-mode fetch requires a user page and is decided by NX only; PKRU
  // never governs instruction fetch.
  perms.executable = translation.user && translation.executable;

  if (!translation.user) {
    // User access to a supervisor page is denied regardless of PKRU.
    perms.readable = false;
    perms.writable = false;
    perms.pkru_applied = false;
    return perms;
  }

  perms.pkru_applied = true;
  const unsigned key = translation.pkey;
  const bool access_disabled = pkru.accessDisabled(key);
  perms.readable = !access_disabled;
  perms.writable = translation.writable && !access_disabled &&
                   !pkru.writeDisabled(key);
  return perms;
}

} // namespace mpk_audit

#endif // MPK_AUDIT_PAGE_TABLE_HPP
