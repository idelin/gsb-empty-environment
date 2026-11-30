#ifndef EPT_EPT_MANAGER_HPP
#define EPT_EPT_MANAGER_HPP

#include <algorithm>
#include <cstddef>
#include <stdexcept>
#include <vector>

#include "ept_page_table.hpp"
#include "ept_types.hpp"

namespace ept {

struct TlbEntry {
  u64 context = 0;
  u64 gpa_base = 0;
  u64 hpa_base = 0;
  u64 size = 0;
  unsigned level = 0;
  Permissions perms{};
  unsigned emt = 0;
  bool accessed_seen = false;
  bool dirty_seen = false;

  bool contains(u64 gpa) const {
    return gpa >= gpa_base && gpa - gpa_base < size;
  }
};

// Per-vCPU simulated EPT TLB.  A single-context INVEPT invalidates every
// translation belonging to the named EPTP on this logical processor; a
// global INVEPT invalidates all contexts.
class EptTlb {
 public:
  explicit EptTlb(u64 context) : context_(context) {}

  u64 context() const { return context_; }

  const TlbEntry* lookup(u64 gpa) const {
    for (const TlbEntry& entry : entries_) {
      if (entry.contains(gpa)) {
        return &entry;
      }
    }
    return nullptr;
  }

  TlbEntry* lookup(u64 gpa) {
    for (TlbEntry& entry : entries_) {
      if (entry.contains(gpa)) {
        return &entry;
      }
    }
    return nullptr;
  }

  void insert(TlbEntry entry) {
    entry.context = context_;
    entries_.push_back(entry);
  }

  void apply(const InvalidationPlan& plan) {
    if (plan.scope == InveptScope::Global) {
      entries_.clear();
      return;
    }
    if (plan.scope == InveptScope::SingleContext) {
      entries_.erase(
          std::remove_if(entries_.begin(), entries_.end(),
                         [&plan](const TlbEntry& entry) {
                           return entry.context == plan.eptp;
                         }),
          entries_.end());
    }
  }

  void flush_all() { entries_.clear(); }

  std::size_t size() const { return entries_.size(); }

  const std::vector<TlbEntry>& entries() const { return entries_; }

 private:
  u64 context_;
  std::vector<TlbEntry> entries_;
};

inline InvalidationPlan make_global_invalidation_plan() {
  InvalidationPlan plan;
  plan.add_global();
  return plan;
}

struct AccessCheck {
  bool allowed = true;
  u8 denied = 0;
  EptViolationReason reason = EptViolationReason::None;
};

inline AccessCheck check_permissions(const Permissions& perms, Access access,
                                     CpuMode mode, bool mbec_enabled) {
  AccessCheck check;
  if (has_access(access, Access::Read) && !perms.read) {
    check.allowed = false;
    check.denied |= static_cast<u8>(Access::Read);
    check.reason = EptViolationReason::ReadDenied;
  }
  if (has_access(access, Access::Write) && !perms.write) {
    check.allowed = false;
    check.denied |= static_cast<u8>(Access::Write);
    if (check.reason == EptViolationReason::None) {
      check.reason = EptViolationReason::WriteDenied;
    }
  }
  if (has_access(access, Access::Execute)) {
    if (!perms.execute) {
      check.allowed = false;
      check.denied |= static_cast<u8>(Access::Execute);
      if (check.reason == EptViolationReason::None) {
        check.reason = EptViolationReason::ExecuteDenied;
      }
    } else if (mbec_enabled && mode == CpuMode::User &&
               !perms.execute_user) {
      check.allowed = false;
      check.denied |= static_cast<u8>(Access::Execute);
      if (check.reason == EptViolationReason::None) {
        check.reason = EptViolationReason::UserExecuteDenied;
      }
    }
  }
  return check;
}

struct AccessResult {
  EptStatus status = EptStatus::Ok;
  EptViolationReason violation = EptViolationReason::None;
  EptMisconfigReason misconfig = EptMisconfigReason::None;
  u64 gpa = 0;
  u64 hpa = 0;
  unsigned level = 0;
  u8 denied = 0;
  bool from_tlb = false;
  bool dirty_logged = false;

  bool ok() const { return status == EptStatus::Ok; }
};

class EptManager {
 public:
  explicit EptManager(EptConfig cfg = EptConfig{}, unsigned vcpu_count = 1)
      : ept_(cfg) {
    if (vcpu_count == 0) {
      throw std::invalid_argument("EPT manager needs at least one vCPU");
    }
    tlbs_.reserve(vcpu_count);
    for (unsigned i = 0; i < vcpu_count; ++i) {
      tlbs_.emplace_back(ept_.context_id());
    }
  }

  EptPageTable& page_table() { return ept_; }
  const EptPageTable& page_table() const { return ept_; }
  u64 eptp() const { return ept_.context_id(); }
  unsigned vcpu_count() const {
    return static_cast<unsigned>(tlbs_.size());
  }

  EptTlb& tlb(unsigned vcpu) { return tlbs_.at(vcpu); }
  const EptTlb& tlb(unsigned vcpu) const { return tlbs_.at(vcpu); }

  AccessResult guest_access(unsigned vcpu, u64 gpa, Access access,
                            CpuMode mode = CpuMode::Supervisor) {
    AccessResult result;
    result.gpa = gpa;
    EptTlb& tlb = tlbs_.at(vcpu);

    TlbEntry* cached = tlb.lookup(gpa);
    if (cached != nullptr) {
      const AccessCheck check =
          check_permissions(cached->perms, access, mode,
                            ept_.config().mbec_enabled);
      result.from_tlb = true;
      result.level = cached->level;
      result.denied = check.denied;
      if (!check.allowed) {
        result.status = EptStatus::Violation;
        result.violation = check.reason;
        if (has_access(access, Access::Write) &&
            ept_.is_software_wp(gpa)) {
          ept_.record_software_dirty(gpa);
          result.dirty_logged = true;
        }
        return result;
      }

      if (ept_.ad_enabled()) {
        if (!cached->accessed_seen &&
            ept_.set_accessed_at_level(gpa, cached->level)) {
          cached->accessed_seen = true;
        }
        if (has_access(access, Access::Write) && !cached->dirty_seen &&
            ept_.set_dirty_at_level(gpa, cached->level)) {
          cached->dirty_seen = true;
        }
      }

      result.hpa = cached->hpa_base + (gpa - cached->gpa_base);
      return result;
    }

    const WalkResult walk = ept_.walk(gpa, access, mode, true);
    result.level = walk.level;
    result.denied = walk.denied;
    if (!walk.ok()) {
      result.status = walk.status;
      result.violation = walk.violation;
      result.misconfig = walk.misconfig;
      if (walk.status == EptStatus::Violation &&
          has_access(access, Access::Write) &&
          ept_.is_software_wp(gpa)) {
        ept_.record_software_dirty(gpa);
        result.dirty_logged = true;
      }
      return result;
    }

    const u64 page_size = walk.page_size;
    TlbEntry entry;
    entry.gpa_base = gpa & ~(page_size - 1ull);
    entry.hpa_base = walk.hpa & ~(page_size - 1ull);
    entry.size = page_size;
    entry.level = walk.level;
    entry.perms = walk.effective;
    entry.emt = entry_emt(walk.leaf_entry);
    entry.accessed_seen = walk.accessed;
    entry.dirty_seen = walk.dirty;
    tlb.insert(entry);

    result.hpa = walk.hpa;
    return result;
  }

  void apply_invalidation(const InvalidationPlan& plan) {
    for (EptTlb& tlb : tlbs_) {
      tlb.apply(plan);
    }
  }

  void apply_invalidation(const InvalidationPlan& plan, unsigned vcpu) {
    tlbs_.at(vcpu).apply(plan);
  }

  void apply_global_invalidation() {
    for (EptTlb& tlb : tlbs_) {
      tlb.flush_all();
    }
  }

  MapResult map_range(u64 gpa, u64 hpa, u64 size, Permissions perms,
                      MemoryType emt) {
    return ept_.map_range(gpa, hpa, size, perms, emt);
  }

  ChangeResult unmap_range(u64 gpa, u64 size) {
    return ept_.unmap_range(gpa, size);
  }

  ChangeResult protect_range(u64 gpa, u64 size, Permissions perms) {
    return ept_.protect_range(gpa, size, perms);
  }

  ChangeResult write_protect_range(u64 gpa, u64 size, bool protect) {
    return ept_.write_protect_range(gpa, size, protect);
  }

  SplitResult split_huge_page(u64 gpa, unsigned target_level) {
    return ept_.split_huge_page(gpa, target_level);
  }

  InvalidationPlan start_dirty_log(DirtyMode mode, u64 gpa, u64 size) {
    return ept_.start_dirty_log(mode, gpa, size);
  }

  HarvestResult harvest_dirty_pages(DirtyMode mode, u64 gpa, u64 size) {
    return ept_.harvest_dirty_pages(mode, gpa, size);
  }

  InvalidationPlan stop_dirty_log(DirtyMode mode, u64 gpa, u64 size) {
    return ept_.stop_dirty_log(mode, gpa, size);
  }

 private:
  EptPageTable ept_;
  std::vector<EptTlb> tlbs_;
};

}  // namespace ept

#endif  // EPT_EPT_MANAGER_HPP
