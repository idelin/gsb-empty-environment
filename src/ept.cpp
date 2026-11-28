// SPDX-License-Identifier: MIT
#include "internal.h"

#include <algorithm>
#include <cstdint>
#include <string>

namespace hvgate {
namespace {

using detail::add;
using detail::bit64;
using detail::ept_memory_type;
using detail::high_reserved_mask;
using detail::legal_ept_memory_type;
using detail::phys_mask;
using detail::ranges_overlap;

constexpr std::uint64_t ENTRIES_PER_TABLE = 512ull;
constexpr std::uint64_t FRAME_SIZE = 4096ull;

// Defensive cap so a corrupt table cannot make the walker run away.
constexpr std::size_t MAX_ENTRIES_VISITED = 1u << 20u;

struct Walker {
  const VmxCapabilities& caps;
  const GatePolicy& policy;
  PhysRead8 read8;
  SharedPageRegistry* registry;
  std::uint64_t vm_id;
  Report report;
  std::vector<EptMapping> leaves;
  std::size_t entries_visited = 0;

  std::uint64_t phys_high_mask() const {
    return high_reserved_mask(caps.max_phyaddr_bits);
  }
  std::uint64_t address_mask() const {
    return phys_mask(caps.max_phyaddr_bits);
  }

  // Reserved low bits for each entry flavor (SDM tables 26-11..26-14).
  std::uint64_t nonleaf_reserved_low() const {
    // Bits 3..5 (memory type) and 7 (large page) are reserved; bit 6
    // (ignore PAT) is legal on non-leaf entries. A/D (8/9) only legal with
    // the accessed-dirty extension. R/W/X (0..2) / execute-only (10) legal.
    std::uint64_t mask = EPT_MEM_TYPE_MASK | EPT_LARGE_PAGE | EPT_DIRTY;
    if (!caps.ept_ad_supported) {
      mask |= EPT_ACCESSED;
    }
    return mask;
  }

  std::uint64_t leaf_4k_reserved_low() const {
    // Only the large-page bit is reserved on a 4 KiB leaf. Execute-only is
    // an SDM-defined valid leaf attribute.
    std::uint64_t mask = EPT_LARGE_PAGE;
    if (!caps.ept_ad_supported) {
      mask |= EPT_ACCESSED | EPT_DIRTY;
    }
    return mask;
  }

  std::uint64_t leaf_large_reserved_low() const {
    // Bits 12/13 are reserved on large leaves. Bit 21 is a physical-address
    // bit for a 2 MiB page (and reserved only for a 1 GiB page, handled via
    // the alignment/address checks below).
    std::uint64_t mask = (1ull << 12) | (1ull << 13);
    if (!caps.ept_ad_supported) {
      mask |= EPT_ACCESSED | EPT_DIRTY;
    }
    return mask;
  }

  bool read_entry(std::uint64_t table_pa, std::uint64_t index,
                  std::uint64_t* entry) {
    if (entries_visited >= MAX_ENTRIES_VISITED) {
      add(report, ViolationCode::EptTableDepthExceeded,
          "EPT walk exceeded the maximum number of inspected entries");
      return false;
    }
    ++entries_visited;
    const std::uint64_t entry_pa = table_pa + index * sizeof(std::uint64_t);
    if (!read8(entry_pa, entry)) {
      add(report, ViolationCode::EptReadFailed,
          "unreadable EPT entry at HPA 0x" +
              std::to_string(entry_pa));
      return false;
    }
    return true;
  }

  // SDM 26.2.1: W=1 with R=0 is always an EPT misconfiguration.
  bool misconfig(std::uint64_t entry, std::uint64_t gpa) {
    if (bit64(entry, EPT_W) && !bit64(entry, EPT_R)) {
      add(report, ViolationCode::EptMisconfigWWithoutR,
          "EPT entry has W=1 and R=0 (misconfiguration)", gpa, 0);
      return true;
    }
    return false;
  }

  bool check_common(std::uint64_t entry, std::uint64_t reserved_low,
                    bool leaf_with_memtype, std::uint64_t gpa) {
    bool clean = true;
    if ((entry & reserved_low) != 0) {
      add(report, ViolationCode::EptReservedBitSet,
          "EPT entry reserved low bit set (0x" +
              std::to_string(entry & reserved_low) + ")",
          gpa, 0);
      clean = false;
    }
    if ((entry & phys_high_mask()) != 0) {
      add(report, ViolationCode::EptAddrBeyondMaxphyaddr,
          "EPT entry sets bits at/above MAXPHYADDR", gpa, 0);
      clean = false;
    }
    if (leaf_with_memtype) {
      const std::uint8_t type = ept_memory_type(entry);
      if (!legal_ept_memory_type(type)) {
        add(report, ViolationCode::EptIllegalMemoryType,
            "EPT leaf uses illegal memory type " + std::to_string(type),
            gpa, 0);
        clean = false;
      }
    }
    return clean;
  }

  void check_leaf_isolation(const EptMapping& mapping) {
    const bool large_page =
        (mapping.gpa_last - mapping.gpa_first + 1ull) > FRAME_SIZE;
    for (const ProtectedRange& protected_range : policy.protected_ranges) {
      if (ranges_overlap(mapping.hpa_first, mapping.hpa_last,
                         protected_range.base_hpa,
                         protected_range.last_hpa)) {
        const bool contains_protected =
            mapping.hpa_first <= protected_range.base_hpa &&
            mapping.hpa_last >= protected_range.last_hpa;
        // A large page that fully contains a protected region is a plain
        // protected mapping; a partial overlap straddles the boundary.
        if (large_page && !contains_protected) {
          add(report, ViolationCode::EptLargePageCrossesBoundary,
              std::string("large EPT page partially covers ") +
                  detail::protected_kind_name(protected_range.kind),
              mapping.gpa_first, mapping.hpa_first);
        } else {
          add(report, ViolationCode::EptProtectedMapping,
              std::string("EPT mapping reaches ") +
                  detail::protected_kind_name(protected_range.kind),
              mapping.gpa_first, mapping.hpa_first);
        }
      }
    }

    if (policy.enforce_authorized_phys) {
      bool authorized = false;
      for (const MmioRange& mmio : policy.authorized_mmio) {
        if (mapping.hpa_first >= mmio.base_hpa &&
            mapping.hpa_last <= mmio.last_hpa) {
              authorized = true;
              break;
            }
      }
      if (!authorized) {
        for (const ProtectedRange& protected_range :
             policy.protected_ranges) {
          if (mapping.hpa_first >= protected_range.base_hpa &&
              mapping.hpa_last <= protected_range.last_hpa) {
            authorized = true;
            break;
          }
        }
      }
      if (!authorized) {
        add(report, ViolationCode::EptUnauthorizedMmio,
            "EPT mapping targets an unauthorized physical aperture",
            mapping.gpa_first, mapping.hpa_first);
      }
    }

    if (registry != nullptr && mapping.write) {
      for (std::uint64_t frame = mapping.hpa_first;
           frame <= mapping.hpa_last; frame += FRAME_SIZE) {
        std::uint64_t owner = 0;
        if (registry->find_writable_owner(frame, &owner) &&
            owner != vm_id) {
          add(report, ViolationCode::EptCrossVmWritableAlias,
              "writable frame 0x" + std::to_string(frame) +
                  " is already writable by VM " + std::to_string(owner),
              mapping.gpa_first, frame);
        }
        registry->record_writable(vm_id, frame);
      }
    }
  }

  void emit_leaf(std::uint64_t entry, std::uint64_t gpa_first,
                 std::uint64_t size, std::uint8_t mem_type) {
    const std::uint64_t hpa_base = entry & address_mask();
    EptMapping mapping;
    mapping.gpa_first = gpa_first;
    mapping.gpa_last = gpa_first + size - 1ull;
    mapping.hpa_first = hpa_base;
    mapping.hpa_last = hpa_base + size - 1ull;
    mapping.read = bit64(entry, EPT_R);
    mapping.write = bit64(entry, EPT_W);
    mapping.execute = bit64(entry, EPT_X);
    mapping.memory_type = mem_type;
    leaves.push_back(mapping);
    check_leaf_isolation(mapping);
  }

  // level: 4=PML4, 3=PDPT, 2=PD, 1=PT.
  void walk(std::uint64_t table_pa, unsigned level, std::uint64_t gpa_base) {
    for (std::uint64_t index = 0; index < ENTRIES_PER_TABLE; ++index) {
      std::uint64_t entry = 0;
      if (!read_entry(table_pa, index, &entry)) {
        return;
      }
      const std::uint64_t gpa =
          gpa_base + (index << (3u * (static_cast<unsigned>(level) - 1u) +
                                 12u));

      // Misconfiguration applies even to not-present entries.
      if (misconfig(entry, gpa)) {
        continue;
      }
      if (!bit64(entry, EPT_R) && !bit64(entry, EPT_W) &&
          !bit64(entry, EPT_X)) {
        continue; // Not present: GPA hole.
      }

      const bool large = bit64(entry, EPT_LARGE_PAGE);
      if (level == 1u) {
        check_common(entry, leaf_4k_reserved_low(), true, gpa);
        emit_leaf(entry, gpa, FRAME_SIZE, ept_memory_type(entry));
        continue;
      }

      if (large && (level == 2u || level == 3u)) {
        check_common(entry, leaf_large_reserved_low(), true, gpa);
        const std::uint64_t size =
            level == 3u ? (1ull << 30) : (1ull << 21);
        const std::uint64_t base = entry & address_mask();
        if (level == 3u && (entry & (1ull << 21)) != 0) {
          add(report, ViolationCode::EptReservedBitSet,
              "1 GiB EPT page sets reserved bit 21", gpa, base);
        }
        if ((base & (size - 1ull)) != 0) {
          add(report, ViolationCode::EptReservedBitSet,
              "large page physical base is not aligned to its size", gpa,
              base);
        }
        emit_leaf(entry, gpa, size, ept_memory_type(entry));
        continue;
      }

      // Non-leaf: descend.
      check_common(entry, nonleaf_reserved_low(), false, gpa);
      if (large) { // Large-page bit illegal at PML4/PT.
        add(report, ViolationCode::EptReservedBitSet,
            "large-page bit set at an invalid level", gpa, 0);
      }
      const std::uint64_t next_pa = entry & address_mask();
      walk(next_pa, level - 1u, gpa);
    }
  }
};

void merge_mappings(std::vector<EptMapping>& leaves) {
  if (leaves.empty()) {
    return;
  }
  std::sort(leaves.begin(), leaves.end(),
            [](const EptMapping& a, const EptMapping& b) {
              return a.gpa_first < b.gpa_first;
            });
  std::vector<EptMapping> merged;
  merged.reserve(leaves.size());
  for (const EptMapping& current : leaves) {
    if (!merged.empty()) {
      EptMapping& previous = merged.back();
      const bool contiguous =
          previous.gpa_last + 1ull == current.gpa_first &&
          previous.hpa_last + 1ull == current.hpa_first;
      const bool same_attrs =
          previous.read == current.read && previous.write == current.write &&
          previous.execute == current.execute &&
          previous.memory_type == current.memory_type;
      if (contiguous && same_attrs) {
        previous.gpa_last = current.gpa_last;
        previous.hpa_last = current.hpa_last;
        continue;
      }
    }
    merged.push_back(current);
  }
  leaves.swap(merged);
}

} // namespace

Report audit_ept(const VmcsSnapshot& snap, const VmxCapabilities& caps,
                 const GatePolicy& policy, PhysRead8 read8,
                 SharedPageRegistry* registry, std::uint64_t vm_id,
                 std::vector<EptMapping>* merged_mappings) {
  Walker walker{caps,       policy,    std::move(read8), registry,
                vm_id,      Report(),  {},               0};
  const std::uint64_t pml4_pa =
      snap.eptp & phys_mask(caps.max_phyaddr_bits);
  walker.walk(pml4_pa, 4u, 0);
  merge_mappings(walker.leaves);
  if (merged_mappings != nullptr) {
    *merged_mappings = walker.leaves;
  }
  return std::move(walker.report);
}

} // namespace hvgate
