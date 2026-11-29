#include "cca_verify/rmi_replay.h"

#include <sstream>

namespace cca_verify {

namespace {

VerificationError RmiError(VerificationError::Code code,
                           const std::string& message) {
  return VerificationError{code, message};
}

}  // namespace

RmiReplayer::RmiReplayer(ReplayConfig config, Gpt* gpt)
    : config_(std::move(config)), gpt_(gpt) {
  realms_.reserve(config_.realms.size());
  for (const ReplayRealmConfig& rc : config_.realms) {
    RealmRuntime rt;
    rt.config = rc;
    realms_.push_back(std::move(rt));
  }
}

bool RmiReplayer::IpaProtected(uint32_t realm, uint64_t ipa) const {
  const uint32_t bits =
      realms_[static_cast<size_t>(realm)].config.ipa_bits;
  return (ipa & (1ULL << (bits - 1U))) == 0;
}

VerificationError RmiReplayer::RequireRealm(const RmiEvent& ev,
                                            RealmRuntime** rt) {
  if (ev.realm >= realms_.size()) {
    std::ostringstream os;
    os << "event references unknown realm index " << ev.realm;
    return RmiError(VerificationError::Code::kReplayBadLifecycle, os.str());
  }
  *rt = &realms_[static_cast<size_t>(ev.realm)];
  return VerificationError{};
}

VerificationError RmiReplayer::RequireAlignedRealmPa(const RmiEvent& ev) {
  if (!IsGranuleAligned(ev.pa)) {
    std::ostringstream os;
    os << "PA 0x" << std::hex << ev.pa << std::dec << " is not aligned";
    return RmiError(VerificationError::Code::kReplayBadPas, os.str());
  }
  if (gpt_ == nullptr || !gpt_->IsRealm(ev.pa)) {
    std::ostringstream os;
    os << "PA 0x" << std::hex << ev.pa << std::dec
       << " is not delegated PAS_REALM";
    return RmiError(VerificationError::Code::kReplayBadPas, os.str());
  }
  return VerificationError{};
}

VerificationError RmiReplayer::Replay(const std::vector<RmiEvent>& events) {
  for (const RmiEvent& ev : events) {
    VerificationError err;
    switch (ev.op) {
      case RmiOp::kGranuleDelegate:
        err = DoDelegate(ev);
        break;
      case RmiOp::kDataCreate:
        err = DoDataCreate(ev, false);
        break;
      case RmiOp::kDataCreateUnknown:
        err = DoDataCreate(ev, true);
        break;
      case RmiOp::kDataDestroy:
        err = DoDataDestroy(ev);
        break;
      case RmiOp::kRttInitRipas:
        err = DoInitRipas(ev);
        break;
      case RmiOp::kRttMapUnprotected:
        err = DoMapUnprotected(ev);
        break;
      case RmiOp::kRealmActivate:
        err = DoActivate(ev);
        break;
    }
    if (!err.ok()) {
      return err;
    }
  }
  return VerificationError{};
}

VerificationError RmiReplayer::DoDelegate(const RmiEvent& ev) {
  if (!IsGranuleAligned(ev.pa)) {
    std::ostringstream os;
    os << "delegate PA 0x" << std::hex << ev.pa << std::dec
       << " is not 4 KiB aligned";
    return RmiError(VerificationError::Code::kReplayBadPas, os.str());
  }
  if (gpt_ == nullptr) {
    return RmiError(VerificationError::Code::kReplayBadPas, "null GPT");
  }
  if (gpt_->IsRealm(ev.pa)) {
    auto owner = pa_owner_.find(ev.pa);
    std::ostringstream os;
    os << "granule 0x" << std::hex << ev.pa << std::dec
       << " already delegated PAS_REALM";
    if (owner != pa_owner_.end()) {
      os << " (owned by realm " << owner->second << ")";
    }
    return RmiError(VerificationError::Code::kReplayPaStolen, os.str());
  }
  gpt_->Set(ev.pa, Pas::kRealm);
  return VerificationError{};
}

VerificationError RmiReplayer::DoDataCreate(const RmiEvent& ev,
                                            bool unknown) {
  RealmRuntime* rt = nullptr;
  if (auto err = RequireRealm(ev, &rt); !err.ok()) {
    return err;
  }
  if (auto err = RequireAlignedRealmPa(ev); !err.ok()) {
    return err;
  }
  if (!IsGranuleAligned(ev.ipa)) {
    std::ostringstream os;
    os << "IPA 0x" << std::hex << ev.ipa << std::dec
       << " is not 4 KiB aligned";
    return RmiError(VerificationError::Code::kReplayOutOfRangeIpa, os.str());
  }
  const uint64_t ipa_limit = 1ULL << rt->config.ipa_bits;
  if (ev.ipa >= ipa_limit) {
    std::ostringstream os;
    os << "IPA 0x" << std::hex << ev.ipa << std::dec
       << " outside realm IPA space (limit 0x" << std::hex << ipa_limit
       << std::dec << ")";
    return RmiError(VerificationError::Code::kReplayOutOfRangeIpa, os.str());
  }
  if (!IpaProtected(ev.realm, ev.ipa)) {
    std::ostringstream os;
    os << "data create targets unprotected IPA 0x" << std::hex << ev.ipa
       << std::dec;
    return RmiError(VerificationError::Code::kReplayOutOfRangeIpa, os.str());
  }

  if (!unknown && rt->state != RealmState::kNew) {
    std::ostringstream os;
    os << "RMI_DATA_CREATE on realm " << ev.realm
       << " rejected: realm already ACTIVE";
    return RmiError(VerificationError::Code::kReplayBadLifecycle, os.str());
  }

  // Cross-realm (or duplicate within-realm) PAS_REALM granule theft check.
  auto owner = pa_owner_.find(ev.pa);
  if (owner != pa_owner_.end()) {
    std::ostringstream os;
    os << "PAS_REALM granule 0x" << std::hex << ev.pa << std::dec
       << " already bound to realm " << owner->second;
    return RmiError(VerificationError::Code::kReplayPaStolen, os.str());
  }

  Slot& slot = rt->slots[ev.ipa];
  if (slot.hipas == Hipas::kAssigned) {
    std::ostringstream os;
    os << "IPA 0x" << std::hex << ev.ipa << std::dec
       << " already ASSIGNED (RIPAS "
       << static_cast<unsigned>(slot.ripas)
       << "): overwriting an existing slot is forbidden";
    return RmiError(VerificationError::Code::kReplayBadSlotState, os.str());
  }
  if (slot.ripas == Ripas::kDestroyed) {
    std::ostringstream os;
    os << "IPA 0x" << std::hex << ev.ipa << std::dec
       << " is DESTROYED and cannot be recreated";
    return RmiError(VerificationError::Code::kReplayBadSlotState, os.str());
  }
  if (unknown && slot.ripas != Ripas::kEmpty) {
    std::ostringstream os;
    os << "DATA_CREATE_UNKNOWN requires RIPAS_EMPTY at IPA 0x" << std::hex
       << ev.ipa << std::dec;
    return RmiError(VerificationError::Code::kReplayBadSlotState, os.str());
  }
  if (!unknown && slot.ripas != Ripas::kEmpty &&
      slot.ripas != Ripas::kRam) {
    std::ostringstream os;
    os << "DATA_CREATE requires (UNASSIGNED, EMPTY/RAM) at IPA 0x"
       << std::hex << ev.ipa << std::dec;
    return RmiError(VerificationError::Code::kReplayBadSlotState, os.str());
  }

  slot.hipas = Hipas::kAssigned;
  slot.ripas = unknown ? Ripas::kEmpty : Ripas::kRam;
  slot.pa = ev.pa;
  pa_owner_[ev.pa] = ev.realm;
  return VerificationError{};
}

VerificationError RmiReplayer::DoDataDestroy(const RmiEvent& ev) {
  RealmRuntime* rt = nullptr;
  if (auto err = RequireRealm(ev, &rt); !err.ok()) {
    return err;
  }
  auto it = rt->slots.find(ev.ipa);
  if (it == rt->slots.end() ||
      it->second.hipas != Hipas::kAssigned) {
    std::ostringstream os;
    os << "DATA_DESTROY on unassigned IPA 0x" << std::hex << ev.ipa
       << std::dec;
    return RmiError(VerificationError::Code::kReplayBadSlotState, os.str());
  }
  Slot& slot = it->second;
  if (slot.pa != ev.pa) {
    std::ostringstream os;
    os << "DATA_DESTROY PA 0x" << std::hex << ev.pa << std::dec
       << " does not own IPA 0x" << std::hex << ev.ipa << std::dec;
    return RmiError(VerificationError::Code::kReplayPaStolen, os.str());
  }
  pa_owner_.erase(slot.pa);
  slot.hipas = Hipas::kUnassigned;
  slot.ripas = Ripas::kDestroyed;
  slot.pa = 0;
  return VerificationError{};
}

VerificationError RmiReplayer::DoInitRipas(const RmiEvent& ev) {
  RealmRuntime* rt = nullptr;
  if (auto err = RequireRealm(ev, &rt); !err.ok()) {
    return err;
  }
  if (rt->state != RealmState::kNew) {
    std::ostringstream os;
    os << "RTT_INIT_RIPAS forbidden on ACTIVE realm " << ev.realm;
    return RmiError(VerificationError::Code::kReplayBadLifecycle, os.str());
  }
  if (ev.ipa >= (1ULL << rt->config.ipa_bits) ||
      !IsGranuleAligned(ev.ipa)) {
    std::ostringstream os;
    os << "INIT_RIPAS IPA 0x" << std::hex << ev.ipa << std::dec
       << " out of range or misaligned";
    return RmiError(VerificationError::Code::kReplayOutOfRangeIpa, os.str());
  }
  Slot& slot = rt->slots[ev.ipa];
  if (slot.hipas == Hipas::kAssigned) {
    std::ostringstream os;
    os << "INIT_RIPAS on already ASSIGNED IPA 0x" << std::hex << ev.ipa
       << std::dec;
    return RmiError(VerificationError::Code::kReplayBadSlotState, os.str());
  }
  slot.hipas = Hipas::kUnassigned;
  slot.ripas = Ripas::kRam;
  return VerificationError{};
}

VerificationError RmiReplayer::DoMapUnprotected(const RmiEvent& ev) {
  RealmRuntime* rt = nullptr;
  if (auto err = RequireRealm(ev, &rt); !err.ok()) {
    return err;
  }
  if (ev.ipa >= (1ULL << rt->config.ipa_bits) ||
      !IsGranuleAligned(ev.ipa) || !IsGranuleAligned(ev.pa)) {
    std::ostringstream os;
    os << "MAP_UNPROTECTED misaligned/out-of-range IPA 0x" << std::hex
       << ev.ipa << std::dec << " PA 0x" << std::hex << ev.pa << std::dec;
    return RmiError(VerificationError::Code::kReplayOutOfRangeIpa, os.str());
  }
  if (IpaProtected(ev.realm, ev.ipa)) {
    std::ostringstream os;
    os << "MAP_UNPROTECTED targets protected IPA 0x" << std::hex << ev.ipa
       << std::dec;
    return RmiError(VerificationError::Code::kReplayOutOfRangeIpa, os.str());
  }
  if (gpt_ == nullptr || gpt_->Lookup(ev.pa) != Pas::kNs) {
    std::ostringstream os;
    os << "unprotected IPA 0x" << std::hex << ev.ipa << std::dec
       << " must map a PAS_NS granule, got 0x" << std::hex << ev.pa
       << std::dec;
    return RmiError(VerificationError::Code::kReplayBadPas, os.str());
  }
  Slot& slot = rt->slots[ev.ipa];
  if (slot.hipas == Hipas::kAssigned) {
    std::ostringstream os;
    os << "unprotected IPA 0x" << std::hex << ev.ipa << std::dec
       << " already assigned";
    return RmiError(VerificationError::Code::kReplayBadSlotState, os.str());
  }
  slot.hipas = Hipas::kAssigned;
  slot.ripas = Ripas::kEmpty;
  slot.pa = ev.pa;
  return VerificationError{};
}

VerificationError RmiReplayer::DoActivate(const RmiEvent& ev) {
  RealmRuntime* rt = nullptr;
  if (auto err = RequireRealm(ev, &rt); !err.ok()) {
    return err;
  }
  if (rt->state == RealmState::kActive) {
    std::ostringstream os;
    os << "REALM_ACTIVATE repeated for realm " << ev.realm;
    return RmiError(VerificationError::Code::kReplayBadLifecycle, os.str());
  }
  for (const auto& kv : rt->slots) {
    const Slot& slot = kv.second;
    if (slot.ripas == Ripas::kRam && slot.hipas != Hipas::kAssigned) {
      std::ostringstream os;
      os << "activation with RIPAS_RAM but HIPAS_UNASSIGNED at IPA 0x"
         << std::hex << kv.first << std::dec;
      return RmiError(
          VerificationError::Code::kReplayRamStillUnassigned, os.str());
    }
  }
  rt->state = RealmState::kActive;
  return VerificationError{};
}

RealmState RmiReplayer::realm_state(uint32_t realm) const {
  return realms_[static_cast<size_t>(realm)].state;
}

Hipas RmiReplayer::slot_hipas(uint32_t realm, uint64_t ipa) const {
  const auto& slots = realms_[static_cast<size_t>(realm)].slots;
  auto it = slots.find(ipa);
  return it == slots.end() ? Hipas::kUnassigned : it->second.hipas;
}

Ripas RmiReplayer::slot_ripas(uint32_t realm, uint64_t ipa) const {
  const auto& slots = realms_[static_cast<size_t>(realm)].slots;
  auto it = slots.find(ipa);
  return it == slots.end() ? Ripas::kEmpty : it->second.ripas;
}

}  // namespace cca_verify
