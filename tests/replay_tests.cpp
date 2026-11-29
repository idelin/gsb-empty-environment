#include <vector>

#include "cca_verify/gpt.h"
#include "cca_verify/rmi_replay.h"
#include "test_framework.h"

namespace cca_test {

using cca_verify::Gpt;
using cca_verify::Hipas;
using cca_verify::Pas;
using cca_verify::ReplayConfig;
using cca_verify::ReplayRealmConfig;
using cca_verify::Ripas;
using cca_verify::RmiEvent;
using cca_verify::RmiOp;
using cca_verify::RmiReplayer;
using cca_verify::VerificationError;

namespace {

constexpr uint32_t kIpaBits = 40;
constexpr uint64_t kProtIpa0 = 0x00001000ULL;
constexpr uint64_t kProtIpa1 = 0x00002000ULL;
constexpr uint64_t kProtIpa2 = 0x00003000ULL;
constexpr uint64_t kUnprotIpa = 1ULL << (kIpaBits - 1);

ReplayConfig MakeConfig(int realm_count) {
  ReplayConfig cfg;
  for (int i = 0; i < realm_count; ++i) {
    cfg.realms.push_back(ReplayRealmConfig{
        static_cast<uint32_t>(i + 1), kIpaBits});
  }
  return cfg;
}

RmiEvent Ev(RmiOp op, uint32_t realm, uint64_t pa, uint64_t ipa) {
  RmiEvent e;
  e.op = op;
  e.realm = realm;
  e.pa = pa;
  e.ipa = ipa;
  return e;
}

}  // namespace

TEST_FN(ReplayFullValidLifecycle) {
  Gpt gpt;
  RmiReplayer replayer(MakeConfig(2), &gpt);
  std::vector<RmiEvent> events = {
      Ev(RmiOp::kGranuleDelegate, 0, 0x10000000ULL, 0),
      Ev(RmiOp::kGranuleDelegate, 0, 0x10001000ULL, 0),
      Ev(RmiOp::kGranuleDelegate, 0, 0x10002000ULL, 0),
      // RAM-initialized slot then DATA_CREATE fills it.
      Ev(RmiOp::kRttInitRipas, 0, 0, kProtIpa0),
      Ev(RmiOp::kDataCreate, 0, 0x10000000ULL, kProtIpa0),
      // EMPTY slot filled while NEW.
      Ev(RmiOp::kDataCreate, 0, 0x10001000ULL, kProtIpa1),
      // Unprotected NS mapping.
      Ev(RmiOp::kRttMapUnprotected, 0, 0x80000000ULL, kUnprotIpa),
      Ev(RmiOp::kRealmActivate, 0, 0, 0),
      // Post-activation population must use DATA_CREATE_UNKNOWN.
      Ev(RmiOp::kGranuleDelegate, 0, 0x10003000ULL, 0),
      Ev(RmiOp::kDataCreateUnknown, 0, 0x10003000ULL, kProtIpa2),
      // Realm 1 independent lifecycle.
      Ev(RmiOp::kGranuleDelegate, 1, 0x20000000ULL, 0),
      Ev(RmiOp::kDataCreate, 1, 0x20000000ULL, kProtIpa0),
      Ev(RmiOp::kRealmActivate, 1, 0, 0),
  };
  VerificationError err = replayer.Replay(events);
  CHECK(err.ok());
  if (!err.ok()) {
    std::cerr << err.message << "\n";
  }
  CHECK(replayer.realm_state(0) ==
        cca_verify::RealmState::kActive);
  CHECK(replayer.slot_hipas(0, kProtIpa0) == Hipas::kAssigned);
  CHECK(replayer.slot_ripas(0, kProtIpa0) == Ripas::kRam);
  CHECK(replayer.slot_ripas(0, kProtIpa2) == Ripas::kEmpty);
  CHECK(gpt.IsRealm(0x10003000ULL));
}

TEST_FN(ReplayActiveDataCreateOverwriteRejected) {
  Gpt gpt;
  RmiReplayer replayer(MakeConfig(1), &gpt);
  std::vector<RmiEvent> events = {
      Ev(RmiOp::kGranuleDelegate, 0, 0x10000000ULL, 0),
      Ev(RmiOp::kDataCreate, 0, 0x10000000ULL, kProtIpa0),
      Ev(RmiOp::kRealmActivate, 0, 0, 0),
      Ev(RmiOp::kGranuleDelegate, 0, 0x10001000ULL, 0),
      // DATA_CREATE after ACTIVE on an already ASSIGNED RAM slot.
      Ev(RmiOp::kDataCreate, 0, 0x10001000ULL, kProtIpa0),
  };
  VerificationError err = replayer.Replay(events);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(
               VerificationError::Code::kReplayBadLifecycle));
}

TEST_FN(ReplayActiveInitRipasRejected) {
  Gpt gpt;
  RmiReplayer replayer(MakeConfig(1), &gpt);
  std::vector<RmiEvent> events = {
      Ev(RmiOp::kGranuleDelegate, 0, 0x10000000ULL, 0),
      Ev(RmiOp::kDataCreate, 0, 0x10000000ULL, kProtIpa0),
      Ev(RmiOp::kRealmActivate, 0, 0, 0),
      Ev(RmiOp::kRttInitRipas, 0, 0, kProtIpa1),
  };
  VerificationError err = replayer.Replay(events);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(
               VerificationError::Code::kReplayBadLifecycle));
}

TEST_FN(ReplayDoubleAssignSlotRejected) {
  Gpt gpt;
  RmiReplayer replayer(MakeConfig(1), &gpt);
  std::vector<RmiEvent> events = {
      Ev(RmiOp::kGranuleDelegate, 0, 0x10000000ULL, 0),
      Ev(RmiOp::kGranuleDelegate, 0, 0x10001000ULL, 0),
      Ev(RmiOp::kDataCreate, 0, 0x10000000ULL, kProtIpa0),
      Ev(RmiOp::kDataCreateUnknown, 0, 0x10001000ULL, kProtIpa0),
  };
  VerificationError err = replayer.Replay(events);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(
               VerificationError::Code::kReplayBadSlotState));
}

TEST_FN(ReplayCrossRealmPaTheftRejected) {
  Gpt gpt;
  RmiReplayer replayer(MakeConfig(2), &gpt);
  std::vector<RmiEvent> events = {
      Ev(RmiOp::kGranuleDelegate, 0, 0x10000000ULL, 0),
      Ev(RmiOp::kDataCreate, 0, 0x10000000ULL, kProtIpa0),
      // Realm 1 attempts to bind the same PAS_REALM granule.
      Ev(RmiOp::kDataCreate, 1, 0x10000000ULL, kProtIpa0),
  };
  VerificationError err = replayer.Replay(events);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(VerificationError::Code::kReplayPaStolen));
}

TEST_FN(ReplayDataCreateOnNonRealmPaRejected) {
  Gpt gpt;
 RmiReplayer replayer(MakeConfig(1), &gpt);
  // No DELEGATE: PA remains PAS_NS.
  std::vector<RmiEvent> events = {
      Ev(RmiOp::kDataCreate, 0, 0x10000000ULL, kProtIpa0),
  };
  VerificationError err = replayer.Replay(events);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(VerificationError::Code::kReplayBadPas));
}

TEST_FN(ReplayUnprotectedRealmPaRejected) {
  Gpt gpt;
  RmiReplayer replayer(MakeConfig(1), &gpt);
  std::vector<RmiEvent> events = {
      Ev(RmiOp::kGranuleDelegate, 0, 0x10000000ULL, 0),
      Ev(RmiOp::kRttMapUnprotected, 0, 0x10000000ULL, kUnprotIpa),
  };
  VerificationError err = replayer.Replay(events);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(VerificationError::Code::kReplayBadPas));
}

TEST_FN(ReplayOutOfRangeIpaRejected) {
  Gpt gpt;
  RmiReplayer replayer(MakeConfig(1), &gpt);
  const uint64_t beyond = 1ULL << kIpaBits;
  std::vector<RmiEvent> events = {
      Ev(RmiOp::kGranuleDelegate, 0, 0x10000000ULL, 0),
      Ev(RmiOp::kDataCreate, 0, 0x10000000ULL, beyond),
  };
  VerificationError err = replayer.Replay(events);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(
               VerificationError::Code::kReplayOutOfRangeIpa));
}

TEST_FN(ReplayDataDestroyReleasesOwnership) {
  Gpt gpt;
  RmiReplayer replayer(MakeConfig(1), &gpt);
  std::vector<RmiEvent> events = {
      Ev(RmiOp::kGranuleDelegate, 0, 0x10000000ULL, 0),
      Ev(RmiOp::kDataCreate, 0, 0x10000000ULL, kProtIpa0),
      Ev(RmiOp::kDataDestroy, 0, 0x10000000ULL, kProtIpa0),
  };
  VerificationError err = replayer.Replay(events);
  CHECK(err.ok());
  CHECK(replayer.slot_hipas(0, kProtIpa0) == Hipas::kUnassigned);
  CHECK(replayer.slot_ripas(0, kProtIpa0) == Ripas::kDestroyed);
}

TEST_FN(ReplayActivateWithUnassignedRamRejected) {
  Gpt gpt;
  RmiReplayer replayer(MakeConfig(1), &gpt);
  std::vector<RmiEvent> events = {
      Ev(RmiOp::kRttInitRipas, 0, 0, kProtIpa0),
      Ev(RmiOp::kRealmActivate, 0, 0, 0),
  };
  VerificationError err = replayer.Replay(events);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(
               err.code),
           static_cast<int>(
               VerificationError::Code::kReplayRamStillUnassigned));
}

}  // namespace cca_test
