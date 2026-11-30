#ifndef EPT_EPT_PAGE_TABLE_HPP
#define EPT_EPT_PAGE_TABLE_HPP

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ept_types.hpp"

namespace ept {

class EptPageTable {
 public:
  explicit EptPageTable(EptConfig cfg = EptConfig{}) : cfg_(cfg) {
    validate_config(cfg_);
    if (cfg_.eptp == 0) {
      cfg_.eptp = generate_eptp();
    }
    eptp_ = cfg_.eptp;
    root_ = allocate_table();
  }

  EptPageTable(const EptPageTable&) = delete;
  EptPageTable& operator=(const EptPageTable&) = delete;
  EptPageTable(EptPageTable&&) = default;
  EptPageTable& operator=(EptPageTable&&) = default;

  const EptConfig& config() const { return cfg_; }
  u64 context_id() const { return eptp_; }
  bool ad_enabled() const { return cfg_.ad_enabled; }

  InvalidationPlan set_ad_enabled(bool enabled) {
    InvalidationPlan plan;
    if (cfg_.ad_enabled == enabled) {
      return plan;
    }
    cfg_.ad_enabled = enabled;
    plan.add_single(eptp_, 0, gpa_limit());
    return plan;
  }

  WalkResult query(u64 gpa, Access access,
                   CpuMode mode = CpuMode::Supervisor) const {
    return walk_impl(gpa, access, mode);
  }

  WalkResult walk(u64 gpa, Access access,
                  CpuMode mode = CpuMode::Supervisor,
                  bool update_ad = true) {
    WalkResult result = walk_impl(gpa, access, mode);
    if (result.ok() && update_ad && cfg_.ad_enabled) {
      touch_path(gpa, has_access(access, Access::Write));
      result.accessed = true;
      result.dirty = has_access(access, Access::Write);
    }
    return result;
  }

  bool set_accessed(u64 gpa) { return set_ad_bit(gpa, bit::Accessed); }
  bool set_dirty(u64 gpa) { return set_ad_bit(gpa, bit::Dirty); }

  // Level-aware A/D updates used by the TLB model.  If the cached entry's
  // leaf level no longer matches the current page-table structure (for
  // example, a huge page was split without INVEPT), the stale translation
  // cannot update the new leaf and returns false.  That is exactly the
  // missed-dirty-page failure mode the invalidation plan must prevent.
  bool set_accessed_at_level(u64 gpa, unsigned level) {
    return set_ad_bit_at_level(gpa, level, bit::Accessed);
  }
  bool set_dirty_at_level(u64 gpa, unsigned level) {
    return set_ad_bit_at_level(gpa, level, bit::Dirty);
  }

  MapResult map_range(u64 gpa, u64 hpa, u64 size, Permissions perms,
                      MemoryType emt) {
    MapResult result;
    result.status = validate_map(gpa, hpa, size, perms, emt);
    if (result.status != MapStatus::Ok) {
      return result;
    }

    InvalidationPlan plan;
    u64 pos = gpa;
    u64 hpa_pos = hpa;
    u64 remaining = size;
    while (remaining != 0) {
      const u64 chunk = choose_page_size(pos, hpa_pos, remaining);
      const unsigned level = level_for_page_size(chunk);
      std::optional<u32> table = ensure_table_at_level(level, pos, plan);
      if (!table.has_value()) {
        result.status = MapStatus::CorruptTree;
        return result;
      }

      const std::size_t slot = index_for_level(level, pos);
      u64& entry = tables_[*table]->entries[slot];
      const u64 old = entry;
      const bool old_is_leaf =
          level == 1 ? (old != 0) : ((old & bit::PageSize) != 0);
      const u64 replacement =
          make_leaf_entry(level, hpa_pos, perms, emt, old, old_is_leaf);

      if (old != 0) {
        if (!old_is_leaf) {
          plan.add_single(eptp_, pos, chunk);
        } else {
          const u64 pa_mask = phys_mask_for_level(level);
          const bool same_translation =
              (old & pa_mask) == (replacement & pa_mask) &&
              entry_emt(old) == entry_emt(replacement) &&
              ((old & bit::IgnorePat) != 0) ==
                  ((replacement & bit::IgnorePat) != 0);
          const u64 perm_mask = permission_compare_mask();
          const u64 old_perm = old & perm_mask;
          const u64 new_perm = replacement & perm_mask;
          const bool relaxation_only = (old_perm & ~new_perm) == 0;
          if (!same_translation || !relaxation_only) {
            plan.add_single(eptp_, pos, chunk);
          }
        }
      }

      clear_software_wp_range(pos, chunk);
      entry = replacement;
      result.mappings.push_back(Mapping{pos, hpa_pos, chunk, level});
      pos += chunk;
      hpa_pos += chunk;
      remaining -= chunk;
    }
    plan.normalize();
    result.plan = std::move(plan);
    return result;
  }

  SplitResult split_huge_page(u64 gpa, unsigned target_level) {
    SplitResult result;
    if (target_level < 1 || target_level > 3) {
      result.status = SplitStatus::InvalidLevel;
      return result;
    }
    if (gpa >= gpa_limit()) {
      result.status = SplitStatus::InvalidArgument;
      return result;
    }

    const LeafLocation location = locate_leaf(gpa);
    if (!location.found) {
      result.status = SplitStatus::NotMapped;
      return result;
    }
    result.from_level = location.level;
    result.to_level = target_level;
    if (location.level <= target_level) {
      result.status = SplitStatus::AlreadySmall;
      return result;
    }
    if (validate_leaf(location.entry, location.level) !=
        EptMisconfigReason::None) {
      result.status = SplitStatus::Misconfig;
      return result;
    }

    InvalidationPlan plan;
    if (!split_slot_down_to(location.table, location.level, location.slot,
                            target_level, gpa, plan)) {
      result.status = SplitStatus::Misconfig;
      return result;
    }
    plan.normalize();
    result.plan = std::move(plan);
    result.changed = true;
    result.status = SplitStatus::Ok;
    return result;
  }

  ChangeResult unmap_range(u64 gpa, u64 size) {
    ChangeResult result;
    result.status = validate_plain_range(gpa, size);
    if (result.status != ChangeStatus::Ok) {
      return result;
    }
    InvalidationPlan plan;
    if (!unmap_recursive(root_, 4, gpa, gpa + size, plan, result)) {
      result.status = ChangeStatus::CorruptTree;
      return result;
    }
    clear_software_wp_range(gpa, size);
    plan.normalize();
    sort_and_merge_ranges(result.changed_ranges);
    result.plan = std::move(plan);
    return result;
  }

  ChangeResult protect_range(u64 gpa, u64 size, Permissions perms) {
    ChangeResult result;
    if (perms.write && !perms.read) {
      result.status = ChangeStatus::InvalidArgument;
      return result;
    }
    result.status = validate_plain_range(gpa, size);
    if (result.status != ChangeStatus::Ok) {
      return result;
    }
    InvalidationPlan plan;
    if (!protect_recursive(root_, 4, gpa, gpa + size, perms, plan, result)) {
      result.status = ChangeStatus::CorruptTree;
      return result;
    }
    plan.normalize();
    sort_and_merge_ranges(result.changed_ranges);
    result.plan = std::move(plan);
    return result;
  }

  // Clears W on every 4 KiB page in the range.  Huge pages covering any part
  // of the range are split lazily, preserving all attributes for the 512
  // children.  protect=false only restores pages previously protected by
  // this object; it never widens an unrelated read-only mapping.
  ChangeResult write_protect_range(u64 gpa, u64 size, bool protect) {
    ChangeResult result;
    result.status = validate_plain_range(gpa, size);
    if (result.status != ChangeStatus::Ok) {
      return result;
    }
    InvalidationPlan plan;

    if (protect) {
      for (u64 page = gpa; page < gpa + size; page += kPage4K) {
        if (!ensure_level1(page, plan)) {
          continue;
        }
        u64* entry = entry_ptr(1, page);
        if (entry == nullptr) {
          continue;
        }
        if ((*entry & bit::Write) == 0) {
          continue;
        }
        if (wp_saved_.find(page) == wp_saved_.end()) {
          wp_saved_.emplace(page, *entry);
        }
        *entry &= ~bit::Write;
        plan.add_single(eptp_, page, kPage4K);
        result.changed_ranges.push_back(GpaRange{page, kPage4K});
      }
    } else {
      for (auto it = wp_saved_.begin(); it != wp_saved_.end();) {
        const u64 page = it->first;
        if (page < gpa || page - gpa >= size) {
          ++it;
          continue;
        }
        const u64 saved = it->second;
        u64* entry = entry_ptr(1, page);
        if (entry != nullptr && (*entry & bit::PhysMask4K) ==
                                    (saved & bit::PhysMask4K) &&
            entry_emt(*entry) == entry_emt(saved)) {
          *entry = (*entry & ~bit::Write) | (saved & bit::Write);
          result.changed_ranges.push_back(GpaRange{page, kPage4K});
        }
        it = wp_saved_.erase(it);
      }
    }

    plan.normalize();
    sort_and_merge_ranges(result.changed_ranges);
    result.plan = std::move(plan);
    return result;
  }

  bool is_software_wp(u64 gpa) const {
    const u64 page = gpa & ~(kPage4K - 1);
    return wp_saved_.find(page) != wp_saved_.end();
  }

  void record_software_dirty(u64 gpa) {
    const u64 page = gpa & ~(kPage4K - 1);
    if (wp_saved_.find(page) != wp_saved_.end()) {
      sw_dirty_.insert(page);
    }
  }

  InvalidationPlan start_dirty_log(DirtyMode mode, u64 gpa, u64 size) {
    if (validate_plain_range(gpa, size) != ChangeStatus::Ok) {
      return InvalidationPlan{};
    }
    if (mode == DirtyMode::SoftwareWriteProtect) {
      clear_software_dirty_range(gpa, size);
      ChangeResult result = write_protect_range(gpa, size, true);
      return result.plan;
    }
    return start_hardware_dirty_log(gpa, size);
  }

  HarvestResult harvest_dirty_pages(DirtyMode mode, u64 gpa, u64 size) {
    HarvestResult result;
    result.request_status = validate_plain_range(gpa, size);
    if (result.request_status != ChangeStatus::Ok) {
      return result;
    }
    if (mode == DirtyMode::SoftwareWriteProtect) {
      return harvest_software(gpa, size);
    }
    return harvest_hardware(gpa, size);
  }

  InvalidationPlan stop_dirty_log(DirtyMode mode, u64 gpa, u64 size) {
    if (validate_plain_range(gpa, size) != ChangeStatus::Ok) {
      return InvalidationPlan{};
    }
    if (mode == DirtyMode::SoftwareWriteProtect) {
      ChangeResult result = write_protect_range(gpa, size, false);
      return result.plan;
    }
    return InvalidationPlan{};
  }

  // Raw entry access is intentionally exposed for diagnostics and for
  // fault-injection tests.  The pointer is stable for the lifetime of the
  // table because child tables are individually heap allocated.
  u64* entry_ptr(unsigned level, u64 gpa) {
    if (level < 1 || level > 4 || gpa >= gpa_limit()) {
      return nullptr;
    }
    u32 table = root_;
    for (unsigned current = 4; current > level; --current) {
      const std::size_t slot = index_for_level(current, gpa);
      const u64 entry = tables_[table]->entries[slot];
      if (entry == 0 || (entry & bit::PageSize) != 0) {
        return nullptr;
      }
      const std::optional<u32> child = table_index_from_entry(entry);
      if (!child.has_value()) {
        return nullptr;
      }
      table = *child;
    }
    return &tables_[table]->entries[index_for_level(level, gpa)];
  }

  const u64* entry_ptr(unsigned level, u64 gpa) const {
    return const_cast<EptPageTable*>(this)->entry_ptr(level, gpa);
  }

  bool install_raw_entry(unsigned level, u64 gpa, u64 raw) {
    u64* entry = entry_ptr(level, gpa);
    if (entry == nullptr) {
      return false;
    }
    *entry = raw;
    return true;
  }

  std::size_t table_count() const { return tables_.size(); }

 private:
  struct Table {
    std::array<u64, kEntriesPerTable> entries{};
  };

  struct LeafLocation {
    bool found = false;
    unsigned level = 0;
    u32 table = 0;
    std::size_t slot = 0;
    u64 entry = 0;
  };

  static void validate_config(const EptConfig& cfg) {
    if (cfg.max_phy_addr_bits < 12 || cfg.max_phy_addr_bits > 52) {
      throw std::invalid_argument("EPT max_phy_addr_bits must be in [12, 52]");
    }
    if (cfg.max_gpa_bits < 12 || cfg.max_gpa_bits > 48) {
      throw std::invalid_argument("4-level EPT max_gpa_bits must be in [12, 48]");
    }
  }

  u64 gpa_limit() const { return 1ull << cfg_.max_gpa_bits; }
  u64 phys_limit() const { return 1ull << cfg_.max_phy_addr_bits; }
  u64 valid_phys_mask() const { return phys_limit() - 1ull; }

  u64 permission_compare_mask() const {
    u64 mask = bit::Read | bit::Write | bit::Execute;
    if (cfg_.mbec_enabled) {
      mask |= bit::ExecuteUser;
    }
    return mask;
  }

  static unsigned shift_for_level(unsigned level) {
    return level == 4 ? 39u : (level == 3 ? 30u : (level == 2 ? 21u : 12u));
  }

  static std::size_t index_for_level(unsigned level, u64 gpa) {
    return static_cast<std::size_t>((gpa >> shift_for_level(level)) &
                                    (kEntriesPerTable - 1ull));
  }

  static u64 slot_base(unsigned level, std::size_t slot) {
    return static_cast<u64>(slot) << shift_for_level(level);
  }

  static u64 slot_size(unsigned level) {
    return 1ull << shift_for_level(level);
  }

  u32 allocate_table() {
    tables_.push_back(std::make_unique<Table>());
    const std::size_t index = tables_.size() - 1;
    if (index > 0xFFFFFFFEull) {
      throw std::length_error("too many EPT tables");
    }
    return static_cast<u32>(index);
  }

  u64 make_table_reference(u32 index) const {
    return (static_cast<u64>(index) + 1ull) << bit::PhysShift;
  }

  std::optional<u32> table_index_from_entry(u64 entry) const {
    const u64 pa = entry & bit::PhysMask4K;
    if (pa == 0) {
      return std::nullopt;
    }
    const u64 encoded = pa >> bit::PhysShift;
    if (encoded == 0 || encoded > static_cast<u64>(tables_.size())) {
      return std::nullopt;
    }
    return static_cast<u32>(encoded - 1ull);
  }

  EptMisconfigReason validate_common(u64 entry) const {
    if ((entry & bit::Write) != 0 && (entry & bit::Read) == 0) {
      return EptMisconfigReason::WriteOnlyEntry;
    }
    if (cfg_.strict_high_ignored_bits &&
        (entry & bit::IgnoredHighMask) != 0) {
      return EptMisconfigReason::ReservedHighBits;
    }
    return EptMisconfigReason::None;
  }

  EptMisconfigReason validate_nonleaf(u64 entry, unsigned level) const {
    const EptMisconfigReason common = validate_common(entry);
    if (common != EptMisconfigReason::None) {
      return common;
    }
    if (level == 4 && (entry & bit::PageSize) != 0) {
      return EptMisconfigReason::PsInPml4e;
    }
    const u64 pa = entry & bit::PhysMask4K;
    if ((pa & ~valid_phys_mask()) != 0) {
      return EptMisconfigReason::PhysicalAddressOutOfRange;
    }
    if (!table_index_from_entry(entry).has_value()) {
      return EptMisconfigReason::InvalidTablePointer;
    }
    return EptMisconfigReason::None;
  }

  EptMisconfigReason validate_leaf(u64 entry, unsigned level) const {
    const EptMisconfigReason common = validate_common(entry);
    if (common != EptMisconfigReason::None) {
      return common;
    }
    if (!is_valid_emt(entry_emt(entry))) {
      return EptMisconfigReason::InvalidMemoryType;
    }
    if (level == 3 && !cfg_.one_gb_pages_supported) {
      return EptMisconfigReason::UnsupportedOneGigPage;
    }
    const u64 pa = entry & phys_mask_for_level(level);
    if ((pa & ~valid_phys_mask()) != 0) {
      return EptMisconfigReason::PhysicalAddressOutOfRange;
    }
    if (level == 3 && (entry & bit::ReservedLow1G) != 0) {
      return EptMisconfigReason::ReservedBitHugePage;
    }
    if (level == 2 && (entry & bit::ReservedLow2M) != 0) {
      return EptMisconfigReason::ReservedBitHugePage;
    }
    return EptMisconfigReason::None;
  }

  void finish_leaf(WalkResult& result, u64 entry, unsigned level, bool read,
                   bool write, bool execute, bool execute_user,
                   Access access, CpuMode mode) const {
    result.level = level;
    result.page_size = page_size_for_level(level);
    result.leaf_entry = entry;
    result.effective = Permissions{
        read, write, execute, !cfg_.mbec_enabled || execute_user};

    u8 denied = 0;
    EptViolationReason reason = EptViolationReason::None;
    if (has_access(access, Access::Read) && !read) {
      denied |= static_cast<u8>(Access::Read);
      if (reason == EptViolationReason::None) {
        reason = EptViolationReason::ReadDenied;
      }
    }
    if (has_access(access, Access::Write) && !write) {
      denied |= static_cast<u8>(Access::Write);
      if (reason == EptViolationReason::None) {
        reason = EptViolationReason::WriteDenied;
      }
    }
    if (has_access(access, Access::Execute)) {
      if (!execute) {
        denied |= static_cast<u8>(Access::Execute);
        if (reason == EptViolationReason::None) {
          reason = EptViolationReason::ExecuteDenied;
        }
      } else if (cfg_.mbec_enabled && mode == CpuMode::User &&
                 !execute_user) {
        denied |= static_cast<u8>(Access::Execute);
        if (reason == EptViolationReason::None) {
          reason = EptViolationReason::UserExecuteDenied;
        }
      }
    }

    if (denied != 0) {
      result.status = EptStatus::Violation;
      result.violation = reason;
      result.denied = denied;
      return;
    }

    result.status = EptStatus::Ok;
    result.hpa = (entry & phys_mask_for_level(level)) |
                 (result.gpa & (page_size_for_level(level) - 1ull));
    result.accessed = (entry & bit::Accessed) != 0;
    result.dirty = (entry & bit::Dirty) != 0;
  }

  WalkResult walk_impl(u64 gpa, Access access, CpuMode mode) const {
    WalkResult result;
    result.gpa = gpa;
    if (gpa >= gpa_limit()) {
      result.status = EptStatus::Violation;
      result.violation = EptViolationReason::GpaOutOfRange;
      result.denied = static_cast<u8>(access);
      return result;
    }

    u32 table = root_;
    bool read = true;
    bool write = true;
    bool execute = true;
    bool execute_user = true;

    for (unsigned level = 4; level >= 1; --level) {
      const std::size_t slot = index_for_level(level, gpa);
      const u64 entry = tables_[table]->entries[slot];
      if (entry == 0) {
        result.status = EptStatus::Violation;
        result.violation = EptViolationReason::NotPresent;
        result.denied = static_cast<u8>(access);
        return result;
      }

      const EptMisconfigReason common = validate_common(entry);
      if (common != EptMisconfigReason::None) {
        result.status = EptStatus::Misconfig;
        result.misconfig = common;
        result.misconfig_level = level;
        return result;
      }

      if (level == 4) {
        if ((entry & bit::PageSize) != 0) {
          result.status = EptStatus::Misconfig;
          result.misconfig = EptMisconfigReason::PsInPml4e;
          result.misconfig_level = level;
          return result;
        }
        const EptMisconfigReason bad = validate_nonleaf(entry, level);
        if (bad != EptMisconfigReason::None) {
          result.status = EptStatus::Misconfig;
          result.misconfig = bad;
          result.misconfig_level = level;
          return result;
        }
        read = read && ((entry & bit::Read) != 0);
        write = write && ((entry & bit::Write) != 0);
        execute = execute && ((entry & bit::Execute) != 0);
        const std::optional<u32> child = table_index_from_entry(entry);
        if (!child.has_value()) {
          result.status = EptStatus::Misconfig;
          result.misconfig = EptMisconfigReason::InvalidTablePointer;
          result.misconfig_level = level;
          return result;
        }
        table = *child;
        continue;
      }

      const bool leaf = level == 1 || (entry & bit::PageSize) != 0;
      if (leaf) {
        if (level == 3 && !cfg_.one_gb_pages_supported) {
          result.status = EptStatus::Misconfig;
          result.misconfig = EptMisconfigReason::UnsupportedOneGigPage;
          result.misconfig_level = level;
          return result;
        }
        const EptMisconfigReason bad = validate_leaf(entry, level);
        if (bad != EptMisconfigReason::None) {
          result.status = EptStatus::Misconfig;
          result.misconfig = bad;
          result.misconfig_level = level;
          return result;
        }
        read = read && ((entry & bit::Read) != 0);
        write = write && ((entry & bit::Write) != 0);
        execute = execute && ((entry & bit::Execute) != 0);
        execute_user = (entry & bit::ExecuteUser) != 0;
        finish_leaf(result, entry, level, read, write, execute, execute_user,
                    access, mode);
        return result;
      }

      const EptMisconfigReason bad = validate_nonleaf(entry, level);
      if (bad != EptMisconfigReason::None) {
        result.status = EptStatus::Misconfig;
        result.misconfig = bad;
        result.misconfig_level = level;
        return result;
      }
      read = read && ((entry & bit::Read) != 0);
      write = write && ((entry & bit::Write) != 0);
      execute = execute && ((entry & bit::Execute) != 0);
      const std::optional<u32> child = table_index_from_entry(entry);
      if (!child.has_value()) {
        result.status = EptStatus::Misconfig;
        result.misconfig = EptMisconfigReason::InvalidTablePointer;
        result.misconfig_level = level;
        return result;
      }
      table = *child;
    }

    result.status = EptStatus::Violation;
    result.violation = EptViolationReason::NotPresent;
    return result;
  }

  bool set_ad_bit(u64 gpa, u64 mask) {
    const LeafLocation location = locate_leaf(gpa);
    if (!location.found) {
      return false;
    }
    u64* entry = entry_ptr(location.level, gpa);
    if (entry == nullptr) {
      return false;
    }
    *entry |= mask;
    return true;
  }

  bool set_ad_bit_at_level(u64 gpa, unsigned level, u64 mask) {
    const LeafLocation location = locate_leaf(gpa);
    if (!location.found || location.level != level) {
      return false;
    }
    u64* entry = entry_ptr(level, gpa);
    if (entry == nullptr) {
      return false;
    }
    *entry |= mask;
    return true;
  }

  bool touch_path(u64 gpa, bool dirty) {
    u32 table = root_;
    for (unsigned level = 4; level >= 1; --level) {
      const std::size_t slot = index_for_level(level, gpa);
      u64& entry = tables_[table]->entries[slot];
      if (entry == 0) {
        return false;
      }
      entry |= bit::Accessed;
      const bool leaf = level == 1 || (entry & bit::PageSize) != 0;
      if (leaf) {
        if (dirty) {
          entry |= bit::Dirty;
        }
        return true;
      }
      const std::optional<u32> child = table_index_from_entry(entry);
      if (!child.has_value()) {
        return false;
      }
      table = *child;
    }
    return false;
  }

  LeafLocation locate_leaf(u64 gpa) const {
    LeafLocation location;
    if (gpa >= gpa_limit()) {
      return location;
    }
    u32 table = root_;
    for (unsigned level = 4; level >= 1; --level) {
      const std::size_t slot = index_for_level(level, gpa);
      const u64 entry = tables_[table]->entries[slot];
      if (entry == 0) {
        return location;
      }
      if (level == 1 || (level <= 3 && (entry & bit::PageSize) != 0)) {
        location.found = true;
        location.level = level;
        location.table = table;
        location.slot = slot;
        location.entry = entry;
        return location;
      }
      if (level == 4 && (entry & bit::PageSize) != 0) {
        return location;
      }
      const std::optional<u32> child = table_index_from_entry(entry);
      if (!child.has_value()) {
        return location;
      }
      table = *child;
    }
    return location;
  }

  MapStatus validate_map(u64 gpa, u64 hpa, u64 size, Permissions perms,
                         MemoryType emt) const {
    if (size == 0) {
      return MapStatus::InvalidArgument;
    }
    if ((gpa & (kPage4K - 1ull)) != 0 || (hpa & (kPage4K - 1ull)) != 0 ||
        (size & (kPage4K - 1ull)) != 0) {
      return MapStatus::Misaligned;
    }
    if (gpa >= gpa_limit() || size > gpa_limit() - gpa) {
      return MapStatus::OutOfRange;
    }
    if (hpa >= phys_limit() || size > phys_limit() - hpa) {
      return MapStatus::OutOfRange;
    }
    if (perms.write && !perms.read) {
      return MapStatus::InvalidArgument;
    }
    if (!is_valid_emt(static_cast<unsigned>(emt))) {
      return MapStatus::InvalidArgument;
    }
    return MapStatus::Ok;
  }

  ChangeStatus validate_plain_range(u64 gpa, u64 size) const {
    if (size == 0) {
      return ChangeStatus::InvalidArgument;
    }
    if ((gpa & (kPage4K - 1ull)) != 0 || (size & (kPage4K - 1ull)) != 0) {
      return ChangeStatus::Misaligned;
    }
    if (gpa >= gpa_limit() || size > gpa_limit() - gpa) {
      return ChangeStatus::OutOfRange;
    }
    return ChangeStatus::Ok;
  }

  u64 choose_page_size(u64 gpa, u64 hpa, u64 remaining) const {
    if (cfg_.one_gb_pages_supported && remaining >= kPage1G &&
        (gpa & (kPage1G - 1ull)) == 0 && (hpa & (kPage1G - 1ull)) == 0) {
      return kPage1G;
    }
    if (remaining >= kPage2M && (gpa & (kPage2M - 1ull)) == 0 &&
        (hpa & (kPage2M - 1ull)) == 0) {
      return kPage2M;
    }
    return kPage4K;
  }

  u64 make_leaf_entry(unsigned level, u64 hpa, Permissions perms,
                      MemoryType emt, u64 old, bool old_is_leaf) const {
    u64 entry = permission_bits(perms);
    entry |= (static_cast<u64>(emt) << bit::EmtShift) & bit::EmtMask;
    if (cfg_.map_ignore_pat) {
      entry |= bit::IgnorePat;
    }
    entry |= hpa & phys_mask_for_level(level);
    if (level >= 2) {
      entry |= bit::PageSize;
    }
    if (old_is_leaf &&
        (old & phys_mask_for_level(level)) ==
            (hpa & phys_mask_for_level(level)) &&
        entry_emt(old) == static_cast<unsigned>(emt) &&
        (old & bit::IgnorePat) != 0) {
      entry |= old & (bit::Accessed | bit::Dirty | bit::SuppressVe);
    }
    return entry;
  }

  u64 inherit_child_entry(u64 parent, unsigned parent_level,
                          unsigned child_level, std::size_t index) const {
    const u64 child_size = page_size_for_level(child_level);
    const u64 parent_pa = parent & phys_mask_for_level(parent_level);
    const u64 child_pa = parent_pa + static_cast<u64>(index) * child_size;
    u64 child = parent & ~(bit::PhysMask4K | bit::PageSize);
    child |= child_pa & phys_mask_for_level(child_level);
    if (child_level >= 2) {
      child |= bit::PageSize;
    }
    return child;
  }

  bool split_slot_down_to(u32 table, unsigned level, std::size_t slot,
                          unsigned target_level, u64 gpa,
                          InvalidationPlan& plan) {
    if (level <= target_level) {
      return true;
    }
    if (level < 2 || level > 3) {
      return false;
    }
    u64& entry = tables_[table]->entries[slot];
    if ((entry & bit::PageSize) == 0) {
      return false;
    }
    if (validate_leaf(entry, level) != EptMisconfigReason::None) {
      return false;
    }

    const u64 parent = entry;
    const u64 base = slot_base(level, slot);
    const u32 child = allocate_table();
    for (std::size_t i = 0; i < kEntriesPerTable; ++i) {
      tables_[child]->entries[i] =
          inherit_child_entry(parent, level, level - 1, i);
    }

    u64 replacement = bit::Read | bit::Write | bit::Execute |
                      make_table_reference(child);
    if ((parent & bit::Accessed) != 0) {
      replacement |= bit::Accessed;
    }
    if ((parent & bit::SuppressVe) != 0) {
      replacement |= bit::SuppressVe;
    }
    entry = replacement;
    plan.add_single(eptp_, base, page_size_for_level(level));

    if (level - 1 > target_level) {
      const std::size_t child_slot = index_for_level(level - 1, gpa);
      return split_slot_down_to(child, level - 1, child_slot, target_level,
                                gpa, plan);
    }
    return true;
  }

  std::optional<u32> ensure_table_at_level(unsigned target_level, u64 gpa,
                                           InvalidationPlan& plan) {
    u32 table = root_;
    for (unsigned level = 4; level > target_level; --level) {
      const std::size_t slot = index_for_level(level, gpa);
      u64& entry = tables_[table]->entries[slot];
      if (level <= 3 && (entry & bit::PageSize) != 0) {
        if (!split_slot_down_to(table, level, slot, target_level, gpa, plan)) {
          return std::nullopt;
        }
      }
      if (entry == 0) {
        const u32 child = allocate_table();
        entry = bit::Read | bit::Write | bit::Execute |
                make_table_reference(child);
        table = child;
        continue;
      }
      if ((entry & bit::PageSize) != 0) {
        return std::nullopt;
      }
      const std::optional<u32> child = table_index_from_entry(entry);
      if (!child.has_value()) {
        return std::nullopt;
      }
      entry |= bit::Read | bit::Write | bit::Execute;
      table = *child;
    }
    return table;
  }

  bool ensure_level1(u64 gpa, InvalidationPlan& plan) {
    const LeafLocation location = locate_leaf(gpa);
    if (!location.found) {
      return false;
    }
    if (location.level == 1) {
      return true;
    }
    const SplitResult split = split_huge_page(gpa, 1);
    if (!split.ok()) {
      return false;
    }
    plan.merge(split.plan);
    return true;
  }

  void clear_software_wp_range(u64 gpa, u64 size) {
    if (wp_saved_.empty()) {
      return;
    }
    for (auto it = wp_saved_.begin(); it != wp_saved_.end();) {
      if (it->first >= gpa && it->first - gpa < size) {
        it = wp_saved_.erase(it);
      } else {
        ++it;
      }
    }
  }

  void clear_software_dirty_range(u64 gpa, u64 size) {
    if (sw_dirty_.empty()) {
      return;
    }
    for (auto it = sw_dirty_.begin(); it != sw_dirty_.end();) {
      if (*it >= gpa && *it - gpa < size) {
        it = sw_dirty_.erase(it);
      } else {
        ++it;
      }
    }
  }

  bool unmap_recursive(u32 table, unsigned level, u64 begin, u64 end,
                       InvalidationPlan& plan, ChangeResult& result) {
    const std::size_t first = index_for_level(level, begin);
    const std::size_t last = index_for_level(level, end - 1ull);
    for (std::size_t slot = first; slot <= last; ++slot) {
      const u64 base = slot_base(level, slot);
      const u64 limit = base + slot_size(level);
      if (limit <= begin || base >= end) {
        continue;
      }
      u64& entry = tables_[table]->entries[slot];
      if (entry == 0) {
        continue;
      }

      const bool is_leaf = level == 1 || (level <= 3 && (entry & bit::PageSize) != 0);
      if (is_leaf) {
        if (begin <= base && limit <= end) {
          entry = 0;
          plan.add_single(eptp_, base, slot_size(level));
          result.changed_ranges.push_back(GpaRange{base, slot_size(level)});
          continue;
        }
        if (level == 1) {
          continue;
        }
        if (!split_slot_down_to(table, level, slot, level - 1,
                                begin > base ? begin : base, plan)) {
          return false;
        }
      }

      if ((entry & bit::PageSize) != 0) {
        return false;
      }
      const std::optional<u32> child = table_index_from_entry(entry);
      if (!child.has_value()) {
        return false;
      }
      if (!unmap_recursive(*child, level - 1, begin, end, plan, result)) {
        return false;
      }
    }
    return true;
  }

  u64 with_permissions(u64 entry, Permissions perms) const {
    const u64 mask = permission_compare_mask();
    u64 changed = entry & ~mask;
    changed |= permission_bits(perms) & mask;
    return changed;
  }

  bool protect_recursive(u32 table, unsigned level, u64 begin, u64 end,
                         Permissions perms, InvalidationPlan& plan,
                         ChangeResult& result) {
    const std::size_t first = index_for_level(level, begin);
    const std::size_t last = index_for_level(level, end - 1ull);
    for (std::size_t slot = first; slot <= last; ++slot) {
      const u64 base = slot_base(level, slot);
      const u64 limit = base + slot_size(level);
      if (limit <= begin || base >= end) {
        continue;
      }
      u64& entry = tables_[table]->entries[slot];
      if (entry == 0) {
        continue;
      }

      const bool is_leaf = level == 1 || (level <= 3 && (entry & bit::PageSize) != 0);
      if (is_leaf) {
        if (begin <= base && limit <= end) {
          const u64 replacement = with_permissions(entry, perms);
          if (replacement != entry) {
            const u64 mask = permission_compare_mask();
            const u64 old_perm = entry & mask;
            const u64 new_perm = replacement & mask;
            if ((old_perm & ~new_perm) != 0) {
              plan.add_single(eptp_, base, slot_size(level));
            }
            entry = replacement;
            result.changed_ranges.push_back(GpaRange{base, slot_size(level)});
          }
          continue;
        }
        if (level == 1) {
          continue;
        }
        if (!split_slot_down_to(table, level, slot, level - 1,
                                begin > base ? begin : base, plan)) {
          return false;
        }
      }

      if ((entry & bit::PageSize) != 0) {
        return false;
      }
      const std::optional<u32> child = table_index_from_entry(entry);
      if (!child.has_value()) {
        return false;
      }
      if (!protect_recursive(*child, level - 1, begin, end, perms, plan,
                             result)) {
        return false;
      }
    }
    return true;
  }

  InvalidationPlan start_hardware_dirty_log(u64 gpa, u64 size) {
    InvalidationPlan plan;
    if (!cfg_.ad_enabled) {
      cfg_.ad_enabled = true;
      plan.add_single(eptp_, 0, gpa_limit());
    }
    for (u64 page = gpa; page < gpa + size; page += kPage4K) {
      if (!ensure_level1(page, plan)) {
        continue;
      }
      u64* entry = entry_ptr(1, page);
      if (entry == nullptr) {
        continue;
      }
      if ((*entry & bit::Dirty) != 0) {
        *entry &= ~bit::Dirty;
        plan.add_single(eptp_, page, kPage4K);
      }
    }
    plan.normalize();
    return plan;
  }

  HarvestResult harvest_software(u64 gpa, u64 size) {
    HarvestResult result;
    for (auto it = sw_dirty_.begin(); it != sw_dirty_.end();) {
      const u64 page = *it;
      if (page < gpa || page - gpa >= size) {
        ++it;
        continue;
      }
      result.dirty_pages.push_back(page);
      it = sw_dirty_.erase(it);
    }
    std::sort(result.dirty_pages.begin(), result.dirty_pages.end());
    result.dirty_ranges = pages_to_ranges(result.dirty_pages);
    return result;
  }

  HarvestResult harvest_hardware(u64 gpa, u64 size) {
    HarvestResult result;
    if (!cfg_.ad_enabled) {
      return result;
    }
    InvalidationPlan plan;
    for (u64 page = gpa; page < gpa + size; page += kPage4K) {
      if (!ensure_level1(page, plan)) {
        continue;
      }
      u64* entry = entry_ptr(1, page);
      if (entry == nullptr) {
        continue;
      }
      if ((*entry & bit::Dirty) != 0) {
        result.dirty_pages.push_back(page);
        *entry &= ~bit::Dirty;
        plan.add_single(eptp_, page, kPage4K);
      }
    }
    std::sort(result.dirty_pages.begin(), result.dirty_pages.end());
    result.dirty_ranges = pages_to_ranges(result.dirty_pages);
    plan.normalize();
    result.plan = std::move(plan);
    return result;
  }

  static std::vector<GpaRange> pages_to_ranges(const std::vector<u64>& pages) {
    std::vector<GpaRange> ranges;
    for (const u64 page : pages) {
      if (!ranges.empty() && ranges.back().end() == page) {
        ranges.back().size += kPage4K;
      } else {
        ranges.push_back(GpaRange{page, kPage4K});
      }
    }
    return ranges;
  }

  EptConfig cfg_;
  u64 eptp_ = 0;
  std::vector<std::unique_ptr<Table>> tables_;
  u32 root_ = 0;

  std::unordered_map<u64, u64> wp_saved_;
  std::unordered_set<u64> sw_dirty_;
};

}  // namespace ept

#endif  // EPT_EPT_PAGE_TABLE_HPP
