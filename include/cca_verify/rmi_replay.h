// RMI (Realm Management Interface) state-transition event stream replayer.
//
// The replayer mutates an in-memory GPT/PAS table together with per-Realm
// lifecycle and per-IPA slot state, and validates each event against the
// architecture pre/post-condition matrix. It models the same isolation
// guarantees as the static snapshot verifier but in temporal order.
#ifndef CCA_VERIFY_RMI_REPLAY_H
#define CCA_VERIFY_RMI_REPLAY_H

#include <map>
#include <vector>

#include "cca_verify/gpt.h"
#include "cca_verify/types.h"

namespace cca_verify {

enum class RmiOp : uint8_t {
  kGranuleDelegate,
  kDataCreate,
  kDataCreateUnknown,
  kDataDestroy,
  kRttInitRipas,
  kRttMapUnprotected,
  kRealmActivate,
};

struct RmiEvent {
  RmiOp op = RmiOp::kGranuleDelegate;
  uint32_t realm = 0;       // Realm index (ignored by GRANULE_DELEGATE)
  uint64_t pa = 0;          // Target granule physical address
  uint64_t ipa = 0;         // Target IPA (ignored by DELEGATE/ACTIVATE)
};

struct ReplayRealmConfig {
  uint32_t vmid = 0;
  uint32_t ipa_bits = 40;
};

struct ReplayConfig {
  std::vector<ReplayRealmConfig> realms;
};

class RmiReplayer {
 public:
  RmiReplayer(ReplayConfig config, Gpt* gpt);

  // Replays every event in order, stopping at the first invalid transition.
  VerificationError Replay(const std::vector<RmiEvent>& events);

  RealmState realm_state(uint32_t realm) const;
  Hipas slot_hipas(uint32_t realm, uint64_t ipa) const;
  Ripas slot_ripas(uint32_t realm, uint64_t ipa) const;

 private:
  struct Slot {
    Hipas hipas = Hipas::kUnassigned;
    Ripas ripas = Ripas::kEmpty;
    uint64_t pa = 0;
  };

  struct RealmRuntime {
    ReplayRealmConfig config;
    RealmState state = RealmState::kNew;
    std::map<uint64_t, Slot> slots;
  };

  VerificationError DoDelegate(const RmiEvent& ev);
  VerificationError DoDataCreate(const RmiEvent& ev, bool unknown);
  VerificationError DoDataDestroy(const RmiEvent& ev);
  VerificationError DoInitRipas(const RmiEvent& ev);
  VerificationError DoMapUnprotected(const RmiEvent& ev);
  VerificationError DoActivate(const RmiEvent& ev);
  VerificationError RequireRealm(const RmiEvent& ev, RealmRuntime** rt);
  VerificationError RequireAlignedRealmPa(const RmiEvent& ev);
  bool IpaProtected(uint32_t realm, uint64_t ipa) const;

  ReplayConfig config_;
  Gpt* gpt_;
  std::vector<RealmRuntime> realms_;
  // Maps a PAS_REALM granule to the Realm that currently owns it.
  std::map<uint64_t, uint32_t> pa_owner_;
};

}  // namespace cca_verify

#endif  // CCA_VERIFY_RMI_REPLAY_H
