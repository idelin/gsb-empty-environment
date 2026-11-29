#include "cca_verify/snapshot_verifier.h"

#include <cstring>
#include <sstream>

namespace cca_verify {

namespace {

VerificationError MakeError(VerificationError::Code code,
                            const std::string& message) {
  return VerificationError{code, message};
}

}  // namespace

SnapshotVerifier::SnapshotVerifier(Snapshot snapshot, PhysReadFn read_phys)
    : snapshot_(std::move(snapshot)), read_phys_(std::move(read_phys)) {}

VerificationError SnapshotVerifier::Verify() {
  if (snapshot_.gpt == nullptr) {
    return MakeError(VerificationError::Code::kGptLookupFailed,
                     "snapshot has no GPT table");
  }

  std::map<uint32_t, uint32_t> seen_vmid;
  for (uint32_t i = 0; i < snapshot_.realms.size(); ++i) {
    const uint32_t vmid = snapshot_.realms[static_cast<size_t>(i)].vmid;
    auto inserted = seen_vmid.emplace(vmid, i);
    if (!inserted.second) {
      std::ostringstream os;
      os << "VMID " << vmid << " reused by realm " << i << " and realm "
         << inserted.first->second;
      return MakeError(VerificationError::Code::kVmidDuplicate, os.str());
    }
  }

  for (uint32_t i = 0; i < snapshot_.realms.size(); ++i) {
    if (auto err = CheckRealm(i); !err.ok()) {
      return err;
    }
    if (auto err = CheckRecs(i); !err.ok()) {
      return err;
    }
  }

  for (uint32_t i = 0; i < snapshot_.realms.size(); ++i) {
    if (auto err = CheckRtt(i); !err.ok()) {
      return err;
    }
  }

  return VerificationError{};
}

VerificationError SnapshotVerifier::RegisterGranule(uint64_t pa,
                                                     uint32_t realm_index,
                                                     OwnerKind kind) {
  if (!IsGranuleAligned(pa)) {
    std::ostringstream os;
    os << "PA 0x" << std::hex << pa << std::dec << " of realm "
       << realm_index << " is not 4 KiB aligned";
    return MakeError(VerificationError::Code::kBadAlignment, os.str());
  }
  const Pas pas = snapshot_.gpt->Lookup(pa);
  if (pas != Pas::kRealm) {
    std::ostringstream os;
    os << "PA 0x" << std::hex << pa << std::dec << " used as realm "
       << realm_index << " " << OwnerKindName(kind) << " has PAS "
       << static_cast<unsigned>(pas) << " instead of PAS_REALM";
    return MakeError(VerificationError::Code::kPasNotRealm, os.str());
  }
  auto inserted = owners_.emplace(pa, Owner{realm_index, kind});
  if (!inserted.second) {
    const Owner& existing = inserted.first->second;
    std::ostringstream os;
    os << "granule 0x" << std::hex << pa << std::dec << " shared by realm "
       << existing.realm_index << " " << OwnerKindName(existing.kind)
       << " and realm " << realm_index << " " << OwnerKindName(kind);
    return MakeError(VerificationError::Code::kGranuleReuse, os.str());
  }
  return VerificationError{};
}

VerificationError SnapshotVerifier::CheckRealm(uint32_t realm_index) {
  const RealmDescriptor& rd =
      snapshot_.realms[static_cast<size_t>(realm_index)];

  if (rd.ipa_bits < kMinIpaBits || rd.ipa_bits > kMaxIpaBits) {
    std::ostringstream os;
    os << "realm " << realm_index << " ipa_bits " << rd.ipa_bits
       << " outside [" << kMinIpaBits << ", " << kMaxIpaBits << "]";
    return MakeError(VerificationError::Code::kBadIpaBits, os.str());
  }
  if (rd.rtt_num_start != 3 && rd.rtt_num_start != 4) {
    std::ostringstream os;
    os << "realm " << realm_index << " unsupported RTT level count "
       << rd.rtt_num_start;
    return MakeError(VerificationError::Code::kBadIpaBits, os.str());
  }
  const uint32_t covered_bits = 12U + 9U * rd.rtt_num_start;
  if (covered_bits < rd.ipa_bits) {
    std::ostringstream os;
    os << "realm " << realm_index << " RTT depth " << rd.rtt_num_start
       << " cannot cover ipa_bits " << rd.ipa_bits;
    return MakeError(VerificationError::Code::kBadIpaBits, os.str());
  }

  if (auto err = RegisterGranule(rd.rd_pa, realm_index, OwnerKind::kRd);
      !err.ok()) {
    return err;
  }
  if (auto err = RegisterGranule(rd.rtt_base, realm_index, OwnerKind::kRtt);
      !err.ok()) {
    return err;
  }
  return VerificationError{};
}

VerificationError SnapshotVerifier::CheckRecs(uint32_t realm_index) {
  const RealmDescriptor& rd =
      snapshot_.realms[static_cast<size_t>(realm_index)];
  if (rd.rec_count == 0) {
    return VerificationError{};
  }
  if (rd.recs == nullptr) {
    std::ostringstream os;
    os << "realm " << realm_index << " declares " << rd.rec_count
       << " RECs but provides no REC array";
    return MakeError(VerificationError::Code::kRecCountMismatch, os.str());
  }
  for (uint32_t i = 0; i < rd.rec_count; ++i) {
    const RecDescriptor& rec = rd.recs[static_cast<size_t>(i)];
    if (auto err = RegisterGranule(rec.rec_pa, realm_index, OwnerKind::kRec);
        !err.ok()) {
      return err;
    }
    for (uint32_t a = 0; a < rec.aux_count; ++a) {
      if (rec.aux_pas == nullptr) {
        return MakeError(VerificationError::Code::kRecCountMismatch,
                         "REC aux array missing");
      }
      if (auto err = RegisterGranule(rec.aux_pas[static_cast<size_t>(a)],
                                     realm_index, OwnerKind::kRecAux);
          !err.ok()) {
        return err;
      }
    }
  }
  return VerificationError{};
}

VerificationError SnapshotVerifier::CheckRtt(uint32_t realm_index) {
  const RealmDescriptor& rd =
      snapshot_.realms[static_cast<size_t>(realm_index)];
  const int levels = static_cast<int>(rd.rtt_num_start);
  const int root_stride = 12 + 9 * (levels - 1);
  const uint64_t root_span = 1ULL << root_stride;
  return WalkRttLevel(realm_index, rd.rtt_base, 0, 0, root_span);
}

VerificationError SnapshotVerifier::WalkRttLevel(
    uint32_t realm_index, uint64_t table_pa, int level, uint64_t ipa_base,
    uint64_t entry_span) {
  const RealmDescriptor& rd =
      snapshot_.realms[static_cast<size_t>(realm_index)];
  const int levels = static_cast<int>(rd.rtt_num_start);
  const uint64_t ipa_limit = 1ULL << rd.ipa_bits;

  if (!read_phys_) {
    return MakeError(VerificationError::Code::kPhysReadFailed,
                     "no physical read callback supplied for RTT walk");
  }

  uint8_t page[kGranuleSize];
  if (!read_phys_(table_pa, page)) {
    std::ostringstream os;
    os << "cannot read RTT granule 0x" << std::hex << table_pa << std::dec;
    return MakeError(VerificationError::Code::kPhysReadFailed, os.str());
  }
  if (!snapshot_.gpt->IsRealm(table_pa)) {
    std::ostringstream os;
    os << "RTT granule 0x" << std::hex << table_pa << std::dec
       << " is not delegated PAS_REALM";
    return MakeError(VerificationError::Code::kRttChildNotRealm, os.str());
  }

  for (int i = 0; i < kRttEntriesPerTable; ++i) {
    uint64_t raw = 0;
    std::memcpy(&raw, page + static_cast<size_t>(i) * sizeof(uint64_t),
                sizeof(raw));

    const uint64_t child_ipa_base =
        ipa_base + static_cast<uint64_t>(i) * entry_span;

    RttEntry entry;
    if (!RttDecode(raw, &entry)) {
      std::ostringstream os;
      os << "malformed RTT entry at level " << level << " index " << i
         << " (raw 0x" << std::hex << raw << std::dec << ")";
      return MakeError(VerificationError::Code::kRttBadEntry, os.str());
    }
    if (!entry.valid || child_ipa_base >= ipa_limit) {
      if (entry.valid) {
        std::ostringstream os;
        os << "valid RTT entry at IPA 0x" << std::hex << child_ipa_base
           << std::dec << " exceeds ipa_bits " << rd.ipa_bits;
        return MakeError(VerificationError::Code::kIpaOutOfRange, os.str());
      }
      continue;
    }

    if (!entry.leaf) {
      if (level == levels - 1) {
        return MakeError(VerificationError::Code::kRttBadEntry,
                         "table descriptor at final RTT level");
      }
      const uint64_t child_pa = entry.out_pa;
      if (!snapshot_.gpt->IsRealm(child_pa)) {
        std::ostringstream os;
        os << "child RTT page 0x" << std::hex << child_pa << std::dec
           << " is not PAS_REALM";
        return MakeError(
            VerificationError::Code::kRttChildNotRealm, os.str());
      }
      auto inserted =
          owners_.emplace(child_pa, Owner{realm_index, OwnerKind::kRtt});
      if (!inserted.second) {
        const Owner& existing = inserted.first->second;
        if (existing.realm_index != realm_index ||
            existing.kind != OwnerKind::kRtt) {
          std::ostringstream os;
          os << "child RTT page 0x" << std::hex << child_pa << std::dec
             << " already owned by realm " << existing.realm_index << " "
             << OwnerKindName(existing.kind);
          return MakeError(
              VerificationError::Code::kRttChildWrongOwner, os.str());
        }
        std::ostringstream os;
        os << "RTT page 0x" << std::hex << child_pa << std::dec
           << " referenced more than once in realm " << realm_index;
        return MakeError(VerificationError::Code::kGranuleReuse, os.str());
      }
      if (auto err = WalkRttLevel(realm_index, child_pa, level + 1,
                                  child_ipa_base, entry_span / 512ULL);
          !err.ok()) {
        return err;
      }
      continue;
    }

    if (auto err =
            CheckLeaf(realm_index, entry, child_ipa_base, entry_span);
        !err.ok()) {
      return err;
    }
  }
  return VerificationError{};
}

VerificationError SnapshotVerifier::CheckLeaf(uint32_t realm_index,
                                              const RttEntry& entry,
                                              uint64_t ipa_base,
                                              uint64_t entry_span) {
  const RealmDescriptor& rd =
      snapshot_.realms[static_cast<size_t>(realm_index)];
  const uint64_t ipa_limit = 1ULL << rd.ipa_bits;

  if (ipa_base + entry_span > ipa_limit) {
    std::ostringstream os;
    os << "leaf at IPA 0x" << std::hex << ipa_base << std::dec
       << " extends beyond ipa limit 0x" << std::hex << ipa_limit
       << std::dec;
    return MakeError(VerificationError::Code::kIpaOutOfRange, os.str());
  }

  if (entry.hipas == Hipas::kUnassigned) {
    return VerificationError{};
  }

  const uint64_t target_pa = entry.out_pa;
  if ((target_pa & (entry_span - 1ULL)) != 0) {
    std::ostringstream os;
    os << "leaf target PA 0x" << std::hex << target_pa << std::dec
       << " not naturally aligned to span 0x" << std::hex << entry_span
       << std::dec;
    return MakeError(
        VerificationError::Code::kRttBadBlockAlignment, os.str());
  }

  const bool is_protected =
      (ipa_base & (1ULL << (rd.ipa_bits - 1U))) == 0;

  if (is_protected) {
    const Pas pas = snapshot_.gpt->Lookup(target_pa);
    if (pas != Pas::kRealm) {
      std::ostringstream os;
      os << "protected IPA 0x" << std::hex << ipa_base << std::dec
         << " maps PA 0x" << std::hex << target_pa << std::dec
         << " with PAS " << static_cast<unsigned>(pas)
         << " instead of PAS_REALM";
      return MakeError(
          VerificationError::Code::kProtectedTargetsNonRealm, os.str());
    }
    auto existing = owners_.find(target_pa);
    if (existing != owners_.end()) {
      const Owner& owner = existing->second;
      if (owner.kind != OwnerKind::kData) {
        std::ostringstream os;
        os << "metadata granule 0x" << std::hex << target_pa << std::dec
           << " (" << OwnerKindName(owner.kind)
           << ") mapped as realm " << realm_index << " guest data at IPA 0x"
           << std::hex << ipa_base << std::dec;
        return MakeError(
            VerificationError::Code::kMetadataMappedAsData, os.str());
      }
      if (owner.realm_index != realm_index) {
        std::ostringstream os;
        os << "PAS_REALM granule 0x" << std::hex << target_pa << std::dec
           << " owned by realm " << owner.realm_index
           << " is also mapped by realm " << realm_index;
        return MakeError(VerificationError::Code::kGranuleReuse, os.str());
      }
      std::ostringstream os;
      os << "realm " << realm_index << " maps PA 0x" << std::hex
         << target_pa << std::dec << " through multiple IPA (alias)";
      return MakeError(
          VerificationError::Code::kProtectedAlias, os.str());
    }
    owners_.emplace(target_pa, Owner{realm_index, OwnerKind::kData});
    return VerificationError{};
  }

  // Unprotected IPA half.
  if (entry.ripas == Ripas::kRam) {
    std::ostringstream os;
    os << "unprotected IPA 0x" << std::hex << ipa_base << std::dec
       << " carries RIPAS_RAM";
    return MakeError(
        VerificationError::Code::kUnprotectedRipasRam, os.str());
  }
  const Pas pas = snapshot_.gpt->Lookup(target_pa);
  if (pas != Pas::kNs) {
    std::ostringstream os;
    os << "unprotected IPA 0x" << std::hex << ipa_base << std::dec
       << " maps PA 0x" << std::hex << target_pa << std::dec
       << " with PAS " << static_cast<unsigned>(pas)
       << " instead of PAS_NS";
    return MakeError(
        VerificationError::Code::kUnprotectedTargetsNonNs, os.str());
  }
  return VerificationError{};
}

const char* SnapshotVerifier::OwnerKindName(OwnerKind kind) {
  switch (kind) {
    case OwnerKind::kRd:
      return "RD";
    case OwnerKind::kRec:
      return "REC";
    case OwnerKind::kRecAux:
      return "REC_AUX";
    case OwnerKind::kRtt:
      return "RTT";
    case OwnerKind::kData:
      return "DATA";
  }
  return "UNKNOWN";
}

}  // namespace cca_verify
