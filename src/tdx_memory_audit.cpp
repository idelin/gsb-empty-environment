#include "tdx_audit/tdx_memory_audit.hpp"

#include <limits>
#include <utility>

namespace tdx_audit {

const char *toString(PageGranularity granularity) {
  switch (granularity) {
  case PageGranularity::Page4K:
    return "4K";
  case PageGranularity::Page2M:
    return "2M";
  case PageGranularity::Page1G:
    return "1G";
  }
  return "unknown";
}

const char *toString(PamtType type) {
  switch (type) {
  case PamtType::Nda:
    return "PT_NDA";
  case PamtType::Reg:
    return "PT_REG";
  case PamtType::Tdr:
    return "PT_TDR";
  case PamtType::Tdcx:
    return "PT_TDCX";
  case PamtType::Tdvpr:
    return "PT_TDVPR";
  case PamtType::Ept:
    return "PT_EPT";
  }
  return "unknown";
}

const char *toString(SeptState state) {
  switch (state) {
  case SeptState::Free:
    return "SEPT_FREE";
  case SeptState::Mapped:
    return "SEPT_MAPPED";
  case SeptState::Pending:
    return "SEPT_PENDING";
  case SeptState::Blocked:
    return "SEPT_BLOCKED";
  case SeptState::PendingBlocked:
    return "SEPT_PENDING_BLOCKED";
  }
  return "unknown";
}

const char *toString(PagePrivacy privacy) {
  return privacy == PagePrivacy::Private ? "private" : "shared";
}

const char *toString(AuditCode code) {
  switch (code) {
  case AuditCode::Ok:
    return "ok";
  case AuditCode::InvalidAlignment:
    return "invalid alignment";
  case AuditCode::InvalidAddress:
    return "invalid address";
  case AuditCode::InvalidEpoch:
    return "invalid epoch";
  case AuditCode::InvalidLevel:
    return "invalid SEPT level";
  case AuditCode::UnknownTd:
    return "unknown TD";
  case AuditCode::TdAlreadyRegistered:
    return "TD already registered";
  case AuditCode::UnknownVcpu:
    return "unknown active vCPU";
  case AuditCode::DuplicateEntry:
    return "duplicate table entry";
  case AuditCode::PamtAlias:
    return "cross-TD PAMT alias";
  case AuditCode::PamtGranularityConflict:
    return "PAMT huge page and child page conflict";
  case AuditCode::PamtOwnerMissing:
    return "PAMT owner TDR is missing";
  case AuditCode::PamtTypeConflict:
    return "PAMT type or range conflict";
  case AuditCode::PamtEntryMissing:
    return "PAMT entry missing";
  case AuditCode::SeptEntryMissing:
    return "SEPT entry missing";
  case AuditCode::SeptStateConflict:
    return "SEPT state transition conflict";
  case AuditCode::SeptSharedBitMismatch:
    return "GPA Shared Bit mismatch";
  case AuditCode::SeptPrivacyMismatch:
    return "private/shared backing mismatch";
  case AuditCode::SeptAliasConflict:
    return "shared/private GPA alias conflict";
  case AuditCode::SeptRangeConflict:
    return "SEPT GPA range overlap";
  case AuditCode::MissingBlock:
    return "MEM.PAGE.BLOCK prerequisite missing";
  case AuditCode::MissingTrack:
    return "TDH.MEM.TRACK prerequisite missing";
  case AuditCode::VcpuEpochNotDrained:
    return "active vCPU has not exited old Epoch";
  case AuditCode::PromoteAlignment:
    return "PROMOTE range is not aligned";
  case AuditCode::PromoteChildState:
    return "PROMOTE child is not MAPPED";
  case AuditCode::PromoteRangeMismatch:
    return "PROMOTE child range mismatch";
  case AuditCode::DemoteState:
    return "DEMOTE source state is invalid";
  case AuditCode::OperationSequence:
    return "invalid memory operation sequence";
  case AuditCode::InternalError:
    return "internal audit error";
  }
  return "unknown audit code";
}

std::uint64_t pageSize(PageGranularity granularity) {
  switch (granularity) {
  case PageGranularity::Page4K:
    return kPageSize4K;
  case PageGranularity::Page2M:
    return kPageSize2M;
  case PageGranularity::Page1G:
    return kPageSize1G;
  }
  return 0;
}

bool isAligned(std::uint64_t address, std::uint64_t alignment) {
  return alignment != 0 && (address & (alignment - 1U)) == 0;
}

std::uint64_t alignDown(std::uint64_t address,
                       std::uint64_t alignment) {
  return address & ~(alignment - 1U);
}

bool rangesOverlapAddresses(std::uint64_t start_a, std::uint64_t size_a,
                           std::uint64_t start_b, std::uint64_t size_b) {
  const std::uint64_t end_a = start_a + size_a - 1U;
  const std::uint64_t end_b = start_b + size_b - 1U;
  return start_a <= end_b && start_b <= end_a;
}

bool isValidSeptTransition(SeptState from, SeptState to) {
  switch (from) {
  case SeptState::Free:
    return to == SeptState::Pending || to == SeptState::Mapped;
  case SeptState::Mapped:
    return to == SeptState::Blocked || to == SeptState::Free;
  case SeptState::Pending:
    return to == SeptState::Mapped ||
           to == SeptState::PendingBlocked || to == SeptState::Free;
  case SeptState::Blocked:
    return to == SeptState::Mapped || to == SeptState::Free;
  case SeptState::PendingBlocked:
    return to == SeptState::Pending || to == SeptState::Free;
  }
  return false;
}

void AuditResult::add(AuditCode code, std::string message,
                      std::uint64_t tdr_pa, std::uint64_t pa,
                      std::uint64_t gpa) {
  violations_.push_back(
      AuditViolation{code, std::move(message), tdr_pa, pa, gpa});
}

void AuditResult::merge(const AuditResult &other) {
  violations_.insert(violations_.end(), other.violations_.begin(),
                     other.violations_.end());
}

bool AuditResult::has(AuditCode code) const {
  for (const AuditViolation &violation : violations_) {
    if (violation.code == code) {
      return true;
    }
  }
  return false;
}

bool PamtKey::operator<(const PamtKey &other) const {
  if (base_pa != other.base_pa) {
    return base_pa < other.base_pa;
  }
  return static_cast<unsigned int>(granularity) <
         static_cast<unsigned int>(other.granularity);
}

bool PamtKey::operator==(const PamtKey &other) const {
  return base_pa == other.base_pa && granularity == other.granularity;
}

bool SeptKey::operator<(const SeptKey &other) const {
  if (gpa != other.gpa) {
    return gpa < other.gpa;
  }
  return root_levels < other.root_levels;
}

bool SeptKey::operator==(const SeptKey &other) const {
  return gpa == other.gpa && root_levels == other.root_levels;
}

AuditResult PamtTree::add(const PamtEntry &entry) {
  AuditResult result = validateCandidate(entry, false);
  if (!result.ok()) {
    return result;
  }
  entries_[PamtKey{entry.base_pa, entry.granularity}] = entry;
  return result;
}

AuditResult PamtTree::remove(std::uint64_t base_pa,
                             PageGranularity granularity) {
  const PamtKey key{base_pa, granularity};
  auto iterator = entries_.find(key);
  if (iterator == entries_.end()) {
    AuditResult result;
    result.add(AuditCode::PamtEntryMissing,
               "PAMT entry does not exist", 0, base_pa, 0);
    return result;
  }
  entries_.erase(iterator);
  return AuditResult{};
}

const PamtEntry *PamtTree::find(std::uint64_t base_pa,
                                PageGranularity granularity) const {
  const PamtKey key{base_pa, granularity};
  auto iterator = entries_.find(key);
  return iterator == entries_.end() ? nullptr : &iterator->second;
}

const PamtEntry *PamtTree::findOverlapping(std::uint64_t pa) const {
  for (const auto &pair : entries_) {
    const PamtEntry &entry = pair.second;
    const std::uint64_t size = pageSize(entry.granularity);
    if (pa >= entry.base_pa && pa < entry.base_pa + size) {
      return &entry;
    }
  }
  return nullptr;
}

std::vector<PamtEntry> PamtTree::entries() const {
  std::vector<PamtEntry> result;
  result.reserve(entries_.size());
  for (const auto &pair : entries_) {
    result.push_back(pair.second);
  }
  return result;
}

std::vector<PamtEntry> PamtTree::entries(PageGranularity granularity) const {
  std::vector<PamtEntry> result;
  for (const auto &pair : entries_) {
    if (pair.second.granularity == granularity) {
      result.push_back(pair.second);
    }
  }
  return result;
}

AuditResult PamtTree::audit() const {
  AuditResult result;
  for (const auto &pair : entries_) {
    result.merge(validateCandidate(pair.second, true));
  }
  return result;
}

void PamtTree::clear() { entries_.clear(); }

AuditResult PamtTree::validateCandidate(const PamtEntry &entry,
                                        bool is_stored) const {
  AuditResult result;
  const std::uint64_t size = pageSize(entry.granularity);
  if (size == 0) {
    result.add(AuditCode::InvalidAddress, "unknown PAMT granularity",
               entry.owner_tdr_pa, entry.base_pa, 0);
    return result;
  }

  if (!isAligned(entry.base_pa, size)) {
    result.add(AuditCode::InvalidAlignment,
               "PAMT base address is not aligned to its granularity",
               entry.owner_tdr_pa, entry.base_pa, 0);
  }
  if (entry.base_pa >
      std::numeric_limits<std::uint64_t>::max() - (size - 1U)) {
    result.add(AuditCode::InvalidAddress, "PAMT range overflows address space",
               entry.owner_tdr_pa, entry.base_pa, 0);
  }

  if (entry.type == PamtType::Nda) {
    if (entry.owner_tdr_pa != 0) {
      result.add(AuditCode::PamtTypeConflict,
                 "PT_NDA entries must not have an OWNER TDR",
                 entry.owner_tdr_pa, entry.base_pa, 0);
    }
  } else {
    if (entry.owner_tdr_pa == 0 ||
        !isAligned(entry.owner_tdr_pa, kPageSize4K)) {
      result.add(AuditCode::PamtOwnerMissing,
                 "assigned PAMT entry requires an aligned OWNER TDR PA",
                 entry.owner_tdr_pa, entry.base_pa, 0);
    } else if (entry.type == PamtType::Tdr) {
      if (entry.owner_tdr_pa != entry.base_pa) {
        result.add(AuditCode::PamtOwnerMissing,
                   "PT_TDR OWNER must equal the TDR physical page",
                   entry.owner_tdr_pa, entry.base_pa, 0);
      }
    } else {
      const PamtEntry *tdr_entry =
          find(entry.owner_tdr_pa, PageGranularity::Page4K);
      if (tdr_entry == nullptr || tdr_entry->type != PamtType::Tdr) {
        result.add(AuditCode::PamtOwnerMissing,
                   "OWNER TDR has no PT_TDR PAMT entry",
                   entry.owner_tdr_pa, entry.base_pa, 0);
      }
    }
  }

  const PamtKey candidate_key{entry.base_pa, entry.granularity};
  for (const auto &pair : entries_) {
    const PamtKey &existing_key = pair.first;
    const PamtEntry &existing = pair.second;
    const std::uint64_t existing_size = pageSize(existing.granularity);

    if (existing_key == candidate_key) {
      if (is_stored) {
        continue;
      }
      if (existing.type == PamtType::Nda &&
          entry.type != PamtType::Nda) {
        continue;
      }
      const AuditCode code =
          entry.owner_tdr_pa == existing.owner_tdr_pa
              ? AuditCode::DuplicateEntry
              : AuditCode::PamtAlias;
      result.add(code, "PAMT physical page is already represented",
                 entry.owner_tdr_pa, entry.base_pa, 0);
      continue;
    }

    if (!rangesOverlapAddresses(entry.base_pa, size, existing.base_pa,
                                existing_size)) {
      continue;
    }

    if (entry.type == PamtType::Nda || existing.type == PamtType::Nda) {
      result.add(AuditCode::PamtTypeConflict,
                 "PT_NDA metadata overlaps an assigned PAMT range",
                 entry.owner_tdr_pa, entry.base_pa, 0);
    } else if (entry.owner_tdr_pa == existing.owner_tdr_pa) {
      result.add(AuditCode::PamtGranularityConflict,
                 "huge PAMT page and its 4K/2M child state overlap",
                 entry.owner_tdr_pa, entry.base_pa, 0);
    } else {
      result.add(AuditCode::PamtAlias,
                 "physical page is owned by more than one TD",
                 entry.owner_tdr_pa, entry.base_pa, 0);
    }
  }

  return result;
}

SeptTree::SeptTree(std::uint64_t owner_tdr_pa)
    : owner_tdr_pa_(owner_tdr_pa) {}

AuditResult SeptTree::add(const SeptEntry &entry) {
  AuditResult result = validateEntry(entry, false);
  if (!result.ok()) {
    return result;
  }
  entries_[SeptKey{entry.gpa, entry.root_levels}] = entry;
  return result;
}

AuditResult SeptTree::transition(std::uint64_t gpa,
                                 unsigned int root_levels,
                                 SeptState target) {
  const SeptKey key{gpa, root_levels};
  auto iterator = entries_.find(key);
  if (iterator == entries_.end()) {
    AuditResult result;
    result.add(AuditCode::SeptEntryMissing, "SEPT entry does not exist",
               owner_tdr_pa_, 0, gpa);
    return result;
  }

  const SeptState current = iterator->second.state;
  if (!isValidSeptTransition(current, target)) {
    AuditResult result;
    result.add(AuditCode::SeptStateConflict,
               std::string("invalid SEPT transition ") +
                   toString(current) + " -> " + toString(target),
               owner_tdr_pa_, iterator->second.hpa, gpa);
    return result;
  }

  iterator->second.state = target;
  return AuditResult{};
}

AuditResult SeptTree::remove(std::uint64_t gpa,
                             unsigned int root_levels) {
  const SeptKey key{gpa, root_levels};
  auto iterator = entries_.find(key);
  if (iterator == entries_.end()) {
    AuditResult result;
    result.add(AuditCode::SeptEntryMissing, "SEPT entry does not exist",
               owner_tdr_pa_, 0, gpa);
    return result;
  }
  entries_.erase(iterator);
  return AuditResult{};
}

const SeptEntry *SeptTree::find(std::uint64_t gpa,
                                unsigned int root_levels) const {
  const SeptKey key{gpa, root_levels};
  auto iterator = entries_.find(key);
  return iterator == entries_.end() ? nullptr : &iterator->second;
}

std::vector<SeptEntry> SeptTree::entries() const {
  std::vector<SeptEntry> result;
  result.reserve(entries_.size());
  for (const auto &pair : entries_) {
    result.push_back(pair.second);
  }
  return result;
}

AuditResult SeptTree::audit() const {
  AuditResult result;
  for (const auto &pair : entries_) {
    result.merge(validateEntry(pair.second, true));
  }
  return result;
}

std::uint64_t SeptTree::owner_tdr_pa() const { return owner_tdr_pa_; }

void SeptTree::clear() { entries_.clear(); }

AuditResult SeptTree::validateEntry(const SeptEntry &entry,
                                    bool is_stored) const {
  AuditResult result;
  const std::uint64_t size = pageSize(entry.granularity);

  if (entry.owner_tdr_pa != owner_tdr_pa_) {
    result.add(AuditCode::UnknownTd, "SEPT entry belongs to another TD",
               entry.owner_tdr_pa, entry.hpa, entry.gpa);
  }
  if (entry.root_levels != 4U && entry.root_levels != 5U) {
    result.add(AuditCode::InvalidLevel,
               "SEPT root must be a 4-level or 5-level table",
               entry.owner_tdr_pa, entry.hpa, entry.gpa);
  }
  if (size == 0) {
    result.add(AuditCode::InvalidAddress, "unknown SEPT granularity",
               entry.owner_tdr_pa, entry.hpa, entry.gpa);
    return result;
  }
  if (!isAligned(entry.gpa, size)) {
    result.add(AuditCode::InvalidAlignment,
               "GPA is not aligned to SEPT entry granularity",
               entry.owner_tdr_pa, entry.hpa, entry.gpa);
  }
  if (!isAligned(entry.hpa, size)) {
    result.add(AuditCode::InvalidAlignment,
               "HPA is not aligned to SEPT entry granularity",
               entry.owner_tdr_pa, entry.hpa, entry.gpa);
  }
  if (entry.state == SeptState::Free) {
    result.add(AuditCode::SeptStateConflict,
               "SEPT_FREE is represented by absence of a live entry",
               entry.owner_tdr_pa, entry.hpa, entry.gpa);
  }

  const bool gpa_has_shared_bit = (entry.gpa & kSharedGpaBit) != 0;
  const bool privacy_is_shared = entry.privacy == PagePrivacy::Shared;
  if (gpa_has_shared_bit != privacy_is_shared) {
    result.add(AuditCode::SeptSharedBitMismatch,
               "GPA Shared Bit does not match entry privacy",
               entry.owner_tdr_pa, entry.hpa, entry.gpa);
  }

  const SeptKey candidate_key{entry.gpa, entry.root_levels};
  if (!is_stored && entries_.find(candidate_key) != entries_.end()) {
    result.add(AuditCode::DuplicateEntry, "SEPT entry already exists",
               entry.owner_tdr_pa, entry.hpa, entry.gpa);
  }

  const std::uint64_t shared_bit_mask = ~kSharedGpaBit;
  for (const auto &pair : entries_) {
    const SeptKey &existing_key = pair.first;
    const SeptEntry &existing = pair.second;
    if (existing_key == candidate_key) {
      continue;
    }

    if (existing.root_levels != entry.root_levels) {
      result.add(AuditCode::InvalidLevel,
                 "a TD cannot mix 4-level and 5-level SEPT roots",
                 entry.owner_tdr_pa, entry.hpa, entry.gpa);
    }

    const std::uint64_t existing_size =
        pageSize(existing.granularity);
    if (rangesOverlapAddresses(entry.gpa, size, existing.gpa,
                               existing_size)) {
      result.add(AuditCode::SeptRangeConflict,
                 "SEPT GPA ranges overlap at different granularities",
                 entry.owner_tdr_pa, entry.hpa, entry.gpa);
    }

    const bool same_gpa_alias =
        (entry.gpa & shared_bit_mask) ==
        (existing.gpa & shared_bit_mask);
    if (same_gpa_alias && entry.privacy != existing.privacy) {
      result.add(AuditCode::SeptAliasConflict,
                 "private and shared GPA alias refer to the same GPA",
                 entry.owner_tdr_pa, entry.hpa, entry.gpa);
    }

    if (entry.hpa == existing.hpa &&
        entry.privacy != existing.privacy) {
      result.add(AuditCode::SeptAliasConflict,
                 "same HPA is mapped through conflicting private/shared SEPT entries",
                 entry.owner_tdr_pa, entry.hpa, entry.gpa);
    }
  }

  return result;
}

AuditResult TdxMemoryAuditor::registerTd(std::uint64_t tdr_pa) {
  if (tdr_pa == 0 || !isAligned(tdr_pa, kPageSize4K)) {
    AuditResult result;
    result.add(AuditCode::InvalidAlignment,
               "TDR physical page must be non-zero and 4K aligned",
               tdr_pa, tdr_pa, 0);
    return result;
  }
  if (tds_.find(tdr_pa) != tds_.end()) {
    AuditResult result;
    result.add(AuditCode::TdAlreadyRegistered, "TDR is already registered",
               tdr_pa, tdr_pa, 0);
    return result;
  }

  PamtEntry tdr_entry;
  tdr_entry.base_pa = tdr_pa;
  tdr_entry.granularity = PageGranularity::Page4K;
  tdr_entry.type = PamtType::Tdr;
  tdr_entry.owner_tdr_pa = tdr_pa;
  tdr_entry.privacy = PagePrivacy::Private;

  AuditResult pamt_result = pamt_.add(tdr_entry);
  if (!pamt_result.ok()) {
    return pamt_result;
  }

  tds_.try_emplace(tdr_pa, tdr_pa);
  return AuditResult{};
}

AuditResult TdxMemoryAuditor::addPamtEntry(const PamtEntry &entry) {
  return pamt_.add(entry);
}

AuditResult TdxMemoryAuditor::registerVcpu(std::uint64_t tdr_pa,
                                           std::uint32_t vcpu_id) {
  TdState *td = findTd(tdr_pa);
  if (td == nullptr) {
    AuditResult result;
    result.add(AuditCode::UnknownTd, "cannot register vCPU for unknown TD",
               tdr_pa, 0, 0);
    return result;
  }
  td->active_vcpus.insert(vcpu_id);
  return AuditResult{};
}

AuditResult TdxMemoryAuditor::recordVcpuExit(
    const VcpuExitRequest &request) {
  if (request.epoch == 0) {
    AuditResult result;
    result.add(AuditCode::InvalidEpoch, "vCPU Epoch must be non-zero",
               request.tdr_pa, 0, 0);
    return result;
  }
  TdState *td = findTd(request.tdr_pa);
  if (td == nullptr) {
    AuditResult result;
    result.add(AuditCode::UnknownTd, "cannot record vCPU exit for unknown TD",
               request.tdr_pa, 0, 0);
    return result;
  }
  if (td->active_vcpus.find(request.vcpu_id) == td->active_vcpus.end()) {
    AuditResult result;
    result.add(AuditCode::UnknownVcpu, "vCPU is not in the active TD set",
               request.tdr_pa, 0, 0);
    return result;
  }
  td->vcpu_exits[request.vcpu_id].insert(request.epoch);
  return AuditResult{};
}

AuditResult TdxMemoryAuditor::trackMemory(const TrackRequest &request) {
  if (request.epoch == 0) {
    AuditResult result;
    result.add(AuditCode::InvalidEpoch, "TRACK Epoch must be non-zero",
               request.tdr_pa, 0, 0);
    return result;
  }
  TdState *td = findTd(request.tdr_pa);
  if (td == nullptr) {
    AuditResult result;
    result.add(AuditCode::UnknownTd, "cannot track memory for unknown TD",
               request.tdr_pa, 0, 0);
    return result;
  }

  bool has_block_for_epoch = false;
  for (const auto &pair : td->blocks) {
    if (pair.second.epoch == request.epoch) {
      has_block_for_epoch = true;
      break;
    }
  }
  if (!has_block_for_epoch) {
    AuditResult result;
    result.add(AuditCode::OperationSequence,
               "TDH.MEM.TRACK requires a preceding MEM.PAGE.BLOCK epoch",
               request.tdr_pa, 0, 0);
    return result;
  }

  td->tracked_epochs.insert(request.epoch);
  return AuditResult{};
}

AuditResult TdxMemoryAuditor::augmentPage(const AugmentRequest &request) {
  TdState *td = findTd(request.tdr_pa);
  if (td == nullptr) {
    AuditResult result;
    result.add(AuditCode::UnknownTd, "AUG targets an unregistered TD",
               request.tdr_pa, request.hpa, request.gpa);
    return result;
  }

  PamtEntry pamt_entry;
  pamt_entry.base_pa = request.hpa;
  pamt_entry.granularity = request.granularity;
  pamt_entry.type = PamtType::Reg;
  pamt_entry.owner_tdr_pa = request.tdr_pa;
  pamt_entry.privacy = request.privacy;

  AuditResult pamt_result = pamt_.add(pamt_entry);
  if (!pamt_result.ok()) {
    return pamt_result;
  }

  SeptEntry sept_entry;
  sept_entry.owner_tdr_pa = request.tdr_pa;
  sept_entry.gpa = request.gpa;
  sept_entry.hpa = request.hpa;
  sept_entry.granularity = request.granularity;
  sept_entry.state =
      request.accepted ? SeptState::Mapped : SeptState::Pending;
  sept_entry.privacy = request.privacy;
  sept_entry.root_levels = request.root_levels;

  AuditResult sept_result = td->sept.add(sept_entry);
  if (!sept_result.ok()) {
    (void)pamt_.remove(request.hpa, request.granularity);
    return sept_result;
  }

  return AuditResult{};
}

AuditResult TdxMemoryAuditor::acceptPage(std::uint64_t tdr_pa,
                                        std::uint64_t gpa,
                                        unsigned int root_levels) {
  TdState *td = findTd(tdr_pa);
  if (td == nullptr) {
    AuditResult result;
    result.add(AuditCode::UnknownTd, "ACCEPT targets an unregistered TD",
               tdr_pa, 0, gpa);
    return result;
  }
  return td->sept.transition(gpa, root_levels, SeptState::Mapped);
}

AuditResult TdxMemoryAuditor::blockPage(const BlockRequest &request) {
  TdState *td = findTd(request.tdr_pa);
  if (td == nullptr) {
    AuditResult result;
    result.add(AuditCode::UnknownTd, "BLOCK targets an unregistered TD",
               request.tdr_pa, 0, request.gpa);
    return result;
  }
  if (request.epoch == 0) {
    AuditResult result;
    result.add(AuditCode::InvalidEpoch, "BLOCK Epoch must be non-zero",
               request.tdr_pa, 0, request.gpa);
    return result;
  }

  const SeptKey target_key{request.gpa, request.root_levels};
  const SeptEntry *mapping = td->sept.find(request.gpa, request.root_levels);
  if (mapping == nullptr) {
    AuditResult result;
    result.add(AuditCode::SeptEntryMissing,
               "BLOCK target has no SEPT entry", request.tdr_pa, 0,
               request.gpa);
    return result;
  }
  if (request.hpa != 0 && request.hpa != mapping->hpa) {
    AuditResult result;
    result.add(AuditCode::SeptPrivacyMismatch,
               "BLOCK HPA does not match SEPT translation", request.tdr_pa,
               request.hpa, request.gpa);
    return result;
  }
  if (request.granularity != mapping->granularity) {
    AuditResult result;
    result.add(AuditCode::SeptStateConflict,
               "BLOCK granularity does not match SEPT entry",
               request.tdr_pa, mapping->hpa, request.gpa);
    return result;
  }
  if (td->blocks.find(target_key) != td->blocks.end()) {
    AuditResult result;
    result.add(AuditCode::OperationSequence,
               "BLOCK ticket already exists for target", request.tdr_pa,
               mapping->hpa, request.gpa);
    return result;
  }

  const SeptState previous_state = mapping->state;
  SeptState blocked_state = SeptState::Free;
  if (previous_state == SeptState::Mapped) {
    blocked_state = SeptState::Blocked;
  } else if (previous_state == SeptState::Pending) {
    blocked_state = SeptState::PendingBlocked;
  } else {
    AuditResult result;
    result.add(AuditCode::SeptStateConflict,
               "only MAPPED or PENDING entries can be BLOCKed",
               request.tdr_pa, mapping->hpa, request.gpa);
    return result;
  }

  AuditResult transition_result =
      td->sept.transition(request.gpa, request.root_levels, blocked_state);
  if (!transition_result.ok()) {
    return transition_result;
  }

  BlockTicket ticket;
  ticket.target = target_key;
  ticket.tdr_pa = request.tdr_pa;
  ticket.epoch = request.epoch;
  ticket.hpa = mapping->hpa;
  ticket.granularity = mapping->granularity;
  ticket.previous_state = previous_state;
  ticket.blocked_state = blocked_state;
  td->blocks.emplace(target_key, ticket);

  return AuditResult{};
}

AuditResult TdxMemoryAuditor::removePage(const RemoveRequest &request) {
  TdState *td = findTd(request.tdr_pa);
  if (td == nullptr) {
    AuditResult result;
    result.add(AuditCode::UnknownTd, "REMOVE targets an unregistered TD",
               request.tdr_pa, request.hpa, request.gpa);
    return result;
  }

  const SeptKey target_key{request.gpa, request.root_levels};
  const SeptEntry *mapping = td->sept.find(request.gpa, request.root_levels);
  if (mapping == nullptr) {
    AuditResult result;
    result.add(AuditCode::SeptEntryMissing, "REMOVE target has no SEPT entry",
               request.tdr_pa, request.hpa, request.gpa);
    return result;
  }

  auto block_iterator = td->blocks.find(target_key);
  if (block_iterator == td->blocks.end()) {
    AuditResult result;
    result.add(AuditCode::MissingBlock,
               "REMOVE requires a preceding MEM.PAGE.BLOCK",
               request.tdr_pa, mapping->hpa, request.gpa);
    return result;
  }

  const BlockTicket &ticket = block_iterator->second;
  if (request.hpa != 0 && request.hpa != mapping->hpa) {
    AuditResult result;
    result.add(AuditCode::SeptPrivacyMismatch,
               "REMOVE HPA does not match SEPT translation", request.tdr_pa,
               request.hpa, request.gpa);
    return result;
  }
  if (request.granularity != mapping->granularity) {
    AuditResult result;
    result.add(AuditCode::SeptStateConflict,
               "REMOVE granularity does not match SEPT entry",
               request.tdr_pa, mapping->hpa, request.gpa);
    return result;
  }
  if (mapping->state != SeptState::Blocked &&
      mapping->state != SeptState::PendingBlocked) {
    AuditResult result;
    result.add(AuditCode::SeptStateConflict,
               "REMOVE requires SEPT_BLOCKED or SEPT_PENDING_BLOCKED",
               request.tdr_pa, mapping->hpa, request.gpa);
    return result;
  }
  if (ticket.blocked_state != mapping->state) {
    AuditResult result;
    result.add(AuditCode::InternalError,
               "BLOCK ticket state disagrees with SEPT state",
               request.tdr_pa, mapping->hpa, request.gpa);
    return result;
  }

  AuditResult barrier_result = checkEpochBarrier(*td, ticket.epoch);
  if (!barrier_result.ok()) {
    return barrier_result;
  }
  AuditResult backing_result = validateMappingBacking(*td, *mapping);
  if (!backing_result.ok()) {
    return backing_result;
  }

  const std::uint64_t hpa = mapping->hpa;
  const PageGranularity granularity = mapping->granularity;
  td->sept.remove(request.gpa, request.root_levels);
  AuditResult pamt_result = pamt_.remove(hpa, granularity);
  if (!pamt_result.ok()) {
    return pamt_result;
  }
  td->blocks.erase(block_iterator);

  return AuditResult{};
}

AuditResult TdxMemoryAuditor::promotePages(const PromoteRequest &request) {
  TdState *td = findTd(request.tdr_pa);
  if (td == nullptr) {
    AuditResult result;
    result.add(AuditCode::UnknownTd, "PROMOTE targets an unregistered TD",
               request.tdr_pa, request.hpa_base, request.gpa_base);
    return result;
  }

  AuditResult result;
  if (!isAligned(request.gpa_base, kPageSize2M)) {
    result.add(AuditCode::PromoteAlignment,
               "PROMOTE GPA base must be 2MB aligned", request.tdr_pa,
               request.hpa_base, request.gpa_base);
  }
  if (!isAligned(request.hpa_base, kPageSize2M)) {
    result.add(AuditCode::PromoteAlignment,
               "PROMOTE HPA base must be 2MB aligned", request.tdr_pa,
               request.hpa_base, request.gpa_base);
  }
  if (request.root_levels != 4U && request.root_levels != 5U) {
    result.add(AuditCode::InvalidLevel, "PROMOTE SEPT root is invalid",
               request.tdr_pa, request.hpa_base, request.gpa_base);
  }
  if ((request.gpa_base & kSharedGpaBit) != 0) {
    result.add(AuditCode::SeptSharedBitMismatch,
               "PROMOTE supports private GPA ranges only", request.tdr_pa,
               request.hpa_base, request.gpa_base);
  }

  struct PlannedChild {
    SeptEntry sept_entry;
    BlockTicket block_ticket;
    std::uint64_t gpa;
    std::uint64_t hpa;
  };
  std::vector<PlannedChild> planned_children;
  planned_children.reserve(kPromoteChildPages);

  std::uint64_t barrier_epoch = 0;
  bool barrier_epoch_valid = false;

  for (std::uint32_t index = 0; index < kPromoteChildPages; ++index) {
    const std::uint64_t offset =
        static_cast<std::uint64_t>(index) * kPageSize4K;
    const std::uint64_t child_gpa = request.gpa_base + offset;
    const std::uint64_t child_hpa = request.hpa_base + offset;
    const SeptKey child_key{child_gpa, request.root_levels};

    const SeptEntry *child = td->sept.find(child_gpa, request.root_levels);
    if (child == nullptr) {
      result.add(AuditCode::SeptEntryMissing,
                 "PROMOTE 4K child SEPT entry is missing", request.tdr_pa,
                 child_hpa, child_gpa);
      continue;
    }
    if (child->granularity != PageGranularity::Page4K) {
      result.add(AuditCode::PromoteRangeMismatch,
                 "PROMOTE child must be a 4K SEPT entry", request.tdr_pa,
                 child_hpa, child_gpa);
    }
    if (child->hpa != child_hpa) {
      result.add(AuditCode::PromoteRangeMismatch,
                 "PROMOTE child HPA is not contiguous with the 2MB base",
                 request.tdr_pa, child_hpa, child_gpa);
    }
    if (child->privacy != PagePrivacy::Private) {
      result.add(AuditCode::SeptPrivacyMismatch,
                 "PROMOTE child is not private", request.tdr_pa, child_hpa,
                 child_gpa);
    }

    auto block_iterator = td->blocks.find(child_key);
    if (block_iterator == td->blocks.end()) {
      result.add(AuditCode::MissingBlock,
                 "PROMOTE child requires a preceding MEM.PAGE.BLOCK",
                 request.tdr_pa, child_hpa, child_gpa);
      continue;
    }

    const BlockTicket &ticket = block_iterator->second;
    if (!barrier_epoch_valid) {
      barrier_epoch = ticket.epoch;
      barrier_epoch_valid = true;
    } else if (ticket.epoch != barrier_epoch) {
      result.add(AuditCode::OperationSequence,
                 "PROMOTE children must share one BLOCK/TRACK Epoch",
                 request.tdr_pa, child_hpa, child_gpa);
    }
    if (ticket.previous_state != SeptState::Mapped) {
      result.add(AuditCode::PromoteChildState,
                 "PROMOTE child was not SEPT_MAPPED before BLOCK",
                 request.tdr_pa, child_hpa, child_gpa);
    }
    if (child->state != SeptState::Blocked ||
        ticket.blocked_state != SeptState::Blocked) {
      result.add(AuditCode::PromoteChildState,
                 "PROMOTE child must be SEPT_BLOCKED after its MAPPED block",
                 request.tdr_pa, child_hpa, child_gpa);
    }

    const PamtEntry *backing = pamt_.find(child_hpa,
                                          PageGranularity::Page4K);
    if (backing == nullptr || backing->type != PamtType::Reg ||
        backing->owner_tdr_pa != request.tdr_pa ||
        backing->privacy != PagePrivacy::Private) {
      result.add(AuditCode::SeptPrivacyMismatch,
                 "PROMOTE child has no unique private PT_REG backing",
                 request.tdr_pa, child_hpa, child_gpa);
    }

    planned_children.push_back(
        PlannedChild{*child, ticket, child_gpa, child_hpa});
  }

  if (barrier_epoch_valid) {
    result.merge(checkEpochBarrier(*td, barrier_epoch));
  } else {
    result.add(AuditCode::MissingBlock,
               "PROMOTE has no BLOCK Epoch to audit", request.tdr_pa,
               request.hpa_base, request.gpa_base);
  }

  if (!result.ok()) {
    return result;
  }
  if (planned_children.size() !=
      static_cast<std::size_t>(kPromoteChildPages)) {
    result.add(AuditCode::InternalError,
               "PROMOTE planned child count is incorrect", request.tdr_pa,
               request.hpa_base, request.gpa_base);
    return result;
  }

  for (const PlannedChild &child : planned_children) {
    td->sept.remove(child.gpa, request.root_levels);
    AuditResult pamt_remove =
        pamt_.remove(child.hpa, PageGranularity::Page4K);
    if (!pamt_remove.ok()) {
      result.merge(pamt_remove);
    }
    td->blocks.erase(child.block_ticket.target);
  }
  if (!result.ok()) {
    return result;
  }

  PamtEntry large_pamt;
  large_pamt.base_pa = request.hpa_base;
  large_pamt.granularity = PageGranularity::Page2M;
  large_pamt.type = PamtType::Reg;
  large_pamt.owner_tdr_pa = request.tdr_pa;
  large_pamt.privacy = PagePrivacy::Private;
  AuditResult large_pamt_result = pamt_.add(large_pamt);
  if (!large_pamt_result.ok()) {
    return large_pamt_result;
  }

  SeptEntry large_sept;
  large_sept.owner_tdr_pa = request.tdr_pa;
  large_sept.gpa = request.gpa_base;
  large_sept.hpa = request.hpa_base;
  large_sept.granularity = PageGranularity::Page2M;
  large_sept.state = SeptState::Mapped;
  large_sept.privacy = PagePrivacy::Private;
  large_sept.root_levels = request.root_levels;
  AuditResult large_sept_result = td->sept.add(large_sept);
  if (!large_sept_result.ok()) {
    (void)pamt_.remove(request.hpa_base, PageGranularity::Page2M);
    return large_sept_result;
  }

  return AuditResult{};
}

AuditResult TdxMemoryAuditor::demotePage(const DemoteRequest &request) {
  TdState *td = findTd(request.tdr_pa);
  if (td == nullptr) {
    AuditResult result;
    result.add(AuditCode::UnknownTd, "DEMOTE targets an unregistered TD",
               request.tdr_pa, request.hpa_base, request.gpa_base);
    return result;
  }

  AuditResult result;
  if (!isAligned(request.gpa_base, kPageSize2M)) {
    result.add(AuditCode::InvalidAlignment,
               "DEMOTE GPA base must be 2MB aligned", request.tdr_pa,
               request.hpa_base, request.gpa_base);
  }
  if (!isAligned(request.hpa_base, kPageSize2M)) {
    result.add(AuditCode::InvalidAlignment,
               "DEMOTE HPA base must be 2MB aligned", request.tdr_pa,
               request.hpa_base, request.gpa_base);
  }

  const SeptEntry *large_mapping =
      td->sept.find(request.gpa_base, request.root_levels);
  if (large_mapping == nullptr) {
    AuditResult missing;
    missing.add(AuditCode::SeptEntryMissing,
                "DEMOTE source 2MB SEPT entry is missing", request.tdr_pa,
                request.hpa_base, request.gpa_base);
    return missing;
  }
  if (large_mapping->granularity != PageGranularity::Page2M) {
    result.add(AuditCode::DemoteState,
               "DEMOTE source must be a 2MB SEPT entry", request.tdr_pa,
               large_mapping->hpa, request.gpa_base);
  }
  if (large_mapping->state != SeptState::Mapped) {
    result.add(AuditCode::DemoteState,
               "DEMOTE source must be SEPT_MAPPED", request.tdr_pa,
               large_mapping->hpa, request.gpa_base);
  }
  if (large_mapping->hpa != request.hpa_base) {
    result.add(AuditCode::PromoteRangeMismatch,
               "DEMOTE HPA base does not match SEPT translation",
               request.tdr_pa, request.hpa_base, request.gpa_base);
  }
  if (large_mapping->privacy != PagePrivacy::Private) {
    result.add(AuditCode::SeptPrivacyMismatch,
               "DEMOTE source must be private", request.tdr_pa,
               large_mapping->hpa, request.gpa_base);
  }

  const PamtEntry *large_backing =
      pamt_.find(request.hpa_base, PageGranularity::Page2M);
  if (large_backing == nullptr ||
      large_backing->type != PamtType::Reg ||
      large_backing->owner_tdr_pa != request.tdr_pa ||
      large_backing->privacy != PagePrivacy::Private) {
    result.add(AuditCode::SeptPrivacyMismatch,
               "DEMOTE source has no unique private 2MB PT_REG backing",
               request.tdr_pa, request.hpa_base, request.gpa_base);
  }

  for (const SeptEntry &existing : td->sept.entries()) {
    if (existing.gpa == request.gpa_base &&
        existing.root_levels == request.root_levels) {
      continue;
    }
    if (rangesOverlapAddresses(request.gpa_base, kPageSize2M, existing.gpa,
                               pageSize(existing.granularity))) {
      result.add(AuditCode::SeptRangeConflict,
                 "DEMOTE range already contains another SEPT entry",
                 request.tdr_pa, existing.hpa, existing.gpa);
    }
  }

  if (!result.ok()) {
    return result;
  }

  td->sept.remove(request.gpa_base, request.root_levels);
  AuditResult pamt_remove =
      pamt_.remove(request.hpa_base, PageGranularity::Page2M);
  if (!pamt_remove.ok()) {
    return pamt_remove;
  }

  for (std::uint32_t index = 0; index < kPromoteChildPages; ++index) {
    const std::uint64_t offset =
        static_cast<std::uint64_t>(index) * kPageSize4K;
    const std::uint64_t child_gpa = request.gpa_base + offset;
    const std::uint64_t child_hpa = request.hpa_base + offset;

    PamtEntry child_pamt;
    child_pamt.base_pa = child_hpa;
    child_pamt.granularity = PageGranularity::Page4K;
    child_pamt.type = PamtType::Reg;
    child_pamt.owner_tdr_pa = request.tdr_pa;
    child_pamt.privacy = PagePrivacy::Private;
    AuditResult pamt_add = pamt_.add(child_pamt);
    if (!pamt_add.ok()) {
      return pamt_add;
    }

    SeptEntry child_sept;
    child_sept.owner_tdr_pa = request.tdr_pa;
    child_sept.gpa = child_gpa;
    child_sept.hpa = child_hpa;
    child_sept.granularity = PageGranularity::Page4K;
    child_sept.state = SeptState::Mapped;
    child_sept.privacy = PagePrivacy::Private;
    child_sept.root_levels = request.root_levels;
    AuditResult sept_add = td->sept.add(child_sept);
    if (!sept_add.ok()) {
      return sept_add;
    }
  }

  return AuditResult{};
}

AuditResult TdxMemoryAuditor::mapSept(const SeptMappingRequest &request) {
  TdState *td = findTd(request.tdr_pa);
  if (td == nullptr) {
    AuditResult result;
    result.add(AuditCode::UnknownTd, "SEPT mapping targets an unregistered TD",
               request.tdr_pa, request.hpa, request.gpa);
    return result;
  }

  SeptEntry entry;
  entry.owner_tdr_pa = request.tdr_pa;
  entry.gpa = request.gpa;
  entry.hpa = request.hpa;
  entry.granularity = request.granularity;
  entry.state = request.state;
  entry.privacy = request.privacy;
  entry.root_levels = request.root_levels;

  AuditResult backing_result = validateMappingBacking(*td, entry);
  if (!backing_result.ok()) {
    return backing_result;
  }
  return td->sept.add(entry);
}

bool TdxMemoryAuditor::hasTd(std::uint64_t tdr_pa) const {
  return tds_.find(tdr_pa) != tds_.end();
}

const PamtTree &TdxMemoryAuditor::pamt() const { return pamt_; }

const SeptTree *TdxMemoryAuditor::sept(std::uint64_t tdr_pa) const {
  const auto iterator = tds_.find(tdr_pa);
  return iterator == tds_.end() ? nullptr : &iterator->second.sept;
}

AuditResult TdxMemoryAuditor::audit() const {
  AuditResult result = pamt_.audit();
  for (const auto &pair : tds_) {
    result.merge(pair.second.sept.audit());
  }
  return result;
}

TdxMemoryAuditor::TdState *TdxMemoryAuditor::findTd(
    std::uint64_t tdr_pa) {
  auto iterator = tds_.find(tdr_pa);
  return iterator == tds_.end() ? nullptr : &iterator->second;
}

const TdxMemoryAuditor::TdState *TdxMemoryAuditor::findTd(
    std::uint64_t tdr_pa) const {
  auto iterator = tds_.find(tdr_pa);
  return iterator == tds_.end() ? nullptr : &iterator->second;
}

AuditResult TdxMemoryAuditor::checkEpochBarrier(
    const TdState &td, std::uint64_t epoch) const {
  AuditResult result;
  if (td.tracked_epochs.find(epoch) == td.tracked_epochs.end()) {
    result.add(AuditCode::MissingTrack,
               "TDH.MEM.TRACK has not completed for BLOCK Epoch",
               td.tdr_pa, 0, 0);
  }
  if (td.active_vcpus.empty()) {
    result.add(AuditCode::VcpuEpochNotDrained,
               "TD has no registered active vCPU Epoch exit", td.tdr_pa, 0,
               0);
  }
  for (std::uint32_t vcpu_id : td.active_vcpus) {
    const auto exits = td.vcpu_exits.find(vcpu_id);
    if (exits == td.vcpu_exits.end() ||
        exits->second.find(epoch) == exits->second.end()) {
      result.add(AuditCode::VcpuEpochNotDrained,
                 "active vCPU has not exited the blocked Epoch", td.tdr_pa, 0,
                 0);
    }
  }
  return result;
}

AuditResult TdxMemoryAuditor::validateMappingBacking(
    const TdState &td, const SeptEntry &entry) const {
  AuditResult result;
  const PamtEntry *backing = pamt_.find(entry.hpa, entry.granularity);
  if (backing == nullptr) {
    const PamtEntry *overlapping = pamt_.findOverlapping(entry.hpa);
    if (overlapping != nullptr) {
      result.add(AuditCode::PamtTypeConflict,
                 "SEPT granularity does not match the overlapping PAMT entry",
                 td.tdr_pa, entry.hpa, entry.gpa);
    } else {
      result.add(AuditCode::PamtEntryMissing,
                 "SEPT mapping has no matching PAMT physical page",
                 td.tdr_pa, entry.hpa, entry.gpa);
    }
    return result;
  }

  if (entry.privacy == PagePrivacy::Private) {
    if (backing->type != PamtType::Reg ||
        backing->owner_tdr_pa != td.tdr_pa ||
        backing->privacy != PagePrivacy::Private) {
      result.add(AuditCode::SeptPrivacyMismatch,
                 "private GPA must map to a private PT_REG owned by this TD",
                 td.tdr_pa, entry.hpa, entry.gpa);
    }
  } else {
    const bool nda_shared_backing = backing->type == PamtType::Nda;
    const bool registered_shared_reg =
        backing->type == PamtType::Reg &&
        backing->privacy == PagePrivacy::Shared &&
        backing->owner_tdr_pa == td.tdr_pa;
    if (!nda_shared_backing && !registered_shared_reg) {
      result.add(AuditCode::SeptPrivacyMismatch,
                 "shared GPA must map to PT_NDA or explicitly shared PT_REG",
                 td.tdr_pa, entry.hpa, entry.gpa);
    }
  }

  return result;
}

} // namespace tdx_audit
