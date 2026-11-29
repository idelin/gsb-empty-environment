// Offline verification of a complete RMM snapshot: GPT/PAS delegation,
// RD/REC unique ownership and RTT HIPAS/RIPAS isolation invariants.
#ifndef CCA_VERIFY_SNAPSHOT_VERIFIER_H
#define CCA_VERIFY_SNAPSHOT_VERIFIER_H

#include <map>
#include <vector>

#include "cca_verify/gpt.h"
#include "cca_verify/rtt.h"
#include "cca_verify/types.h"

namespace cca_verify {

// A point-in-time RMM snapshot: the platform GPT plus every active Realm's
// descriptor hierarchy.
struct Snapshot {
  const Gpt* gpt = nullptr;
  std::vector<RealmDescriptor> realms;
};

// Stateless (per-instance) offline verifier. One instance verifies one
// snapshot; construct a fresh verifier for another snapshot.
class SnapshotVerifier {
 public:
  SnapshotVerifier(Snapshot snapshot, PhysReadFn read_phys);

  // Runs every invariant check and returns the first violation found, or a
  // success result when the snapshot is fully isolated.
  VerificationError Verify();

 private:
  enum class OwnerKind : uint8_t {
    kRd,
    kRec,
    kRecAux,
    kRtt,
    kData,
  };

  struct Owner {
    uint32_t realm_index = 0;
    OwnerKind kind = OwnerKind::kData;
  };

  VerificationError CheckRealm(uint32_t realm_index);
  VerificationError CheckRecs(uint32_t realm_index);
  VerificationError CheckRtt(uint32_t realm_index);
  VerificationError WalkRttLevel(uint32_t realm_index, uint64_t table_pa,
                                 int level, uint64_t ipa_base,
                                 uint64_t entry_span);
  VerificationError CheckLeaf(uint32_t realm_index, const RttEntry& entry,
                              uint64_t ipa_base, uint64_t entry_span);
  VerificationError RegisterGranule(uint64_t pa, uint32_t realm_index,
                                    OwnerKind kind);
  static const char* OwnerKindName(OwnerKind kind);

  Snapshot snapshot_;
  PhysReadFn read_phys_;
  std::map<uint64_t, Owner> owners_;
};

}  // namespace cca_verify

#endif  // CCA_VERIFY_SNAPSHOT_VERIFIER_H
