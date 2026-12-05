#include "iec62351_6/guard.hpp"

#include "iec62351_6/crypto.hpp"

#include <stdexcept>
#include <utility>

namespace iec62351_6 {

void KeyRegistry::addKey(uint32_t key_id, std::vector<uint8_t> secret) {
  keys_[key_id] = KeyMaterial{std::move(secret)};
}

bool KeyRegistry::removeKey(uint32_t key_id) {
  return keys_.erase(key_id) != 0;
}

bool KeyRegistry::contains(uint32_t key_id) const {
  return keys_.find(key_id) != keys_.end();
}

const KeyMaterial* KeyRegistry::findKey(uint32_t key_id) const {
  const auto it = keys_.find(key_id);
  return it == keys_.end() ? nullptr : &it->second;
}

size_t KeyRegistry::size() const noexcept {
  return keys_.size();
}

void KeyRegistry::clear() {
  keys_.clear();
}

SecureFrameGateway::SecureFrameGateway(SecurityPolicy policy, KeyRegistry keys)
    : policy_(std::move(policy)), keys_(std::move(keys)) {}

VerifyResult SecureFrameGateway::verify(const std::vector<uint8_t>& frame,
                                        uint64_t now_unix_ms) {
  return verify(frame.empty() ? nullptr : frame.data(), frame.size(), now_unix_ms);
}

VerifyResult SecureFrameGateway::verify(const uint8_t* frame, size_t size,
                                        uint64_t now_unix_ms) {
  ParseResult parsed = parseFrame(frame, size);
  return verifyParsed(std::move(parsed), now_unix_ms);
}

VerifyResult SecureFrameGateway::verifyParsed(ParseResult parsed, uint64_t now_unix_ms) {
  std::lock_guard<std::mutex> lock(mutex_);

  VerifyResult outcome;
  outcome.parse = std::move(parsed);

  auto reject = [&outcome](RejectReason reason, std::string message) -> VerifyResult {
    outcome.accepted = false;
    outcome.reason = reason;
    outcome.message = std::move(message);
    return outcome;
  };

  if (!outcome.parse.ok) {
    return reject(RejectReason::ParseError, outcome.parse.message);
  }

  const Frame& frame = outcome.parse.frame;
  const ExtendedSecurityInfo& security = frame.security;

  if (security.algorithm == Algorithm::None ||
      security.algorithm != policy_.required_algorithm) {
    return reject(RejectReason::AlgorithmDowngrade,
                  std::string("policy requires ") + algorithmName(policy_.required_algorithm) +
                      ", frame declares " + algorithmName(security.algorithm));
  }

  const uint32_t key_id =
      (static_cast<uint32_t>(security.key_id[0]) << 24) |
      (static_cast<uint32_t>(security.key_id[1]) << 16) |
      (static_cast<uint32_t>(security.key_id[2]) << 8) |
      static_cast<uint32_t>(security.key_id[3]);

  const KeyMaterial* key = keys_.findKey(key_id);
  if (key == nullptr) {
    return reject(RejectReason::UnknownKeyId, "KeyID is not present in the key registry");
  }
  if (key->secret.empty()) {
    return reject(RejectReason::InvalidKeyMaterial, "registered key is empty");
  }
  if (isGmacAlgorithm(security.algorithm) && key->secret.size() != 16) {
    return reject(RejectReason::InvalidKeyMaterial,
                  "AES-GMAC-128 requires a 16-byte AES-128 key");
  }

  const uint64_t now_seconds = now_unix_ms / 1000ULL;
  const uint64_t key_start = static_cast<uint64_t>(security.time_of_current_key);
  const uint64_t key_lifetime_seconds =
      static_cast<uint64_t>(security.time_to_next_key_minutes) * 60ULL;
  const uint64_t key_expiry = key_start + key_lifetime_seconds;
  const uint64_t grace_deadline = key_expiry + policy_.key_grace_seconds;

  if (now_seconds < key_start) {
    return reject(RejectReason::KeyNotYetValid, "current key time is in the future");
  }
  if (now_seconds >= grace_deadline) {
    return reject(RejectReason::KeyExpired, "key is expired and its grace period has ended");
  }

  std::vector<uint8_t> expected_tag;
  try {
    expected_tag = computeMac(frame, *key);
  } catch (const std::exception& error) {
    return reject(RejectReason::InvalidKeyMaterial, error.what());
  }

  if (expected_tag.size() != frame.mac_tag.size() ||
      !crypto::constantTimeEqual(expected_tag.data(), frame.mac_tag.data(),
                                 expected_tag.size())) {
    return reject(RejectReason::AuthenticationFailed,
                  "truncated MAC/GMAC tag mismatch");
  }

  if (frame.kind == FrameKind::Goose && frame.goose.has_event_time) {
    const GooseFields& goose = frame.goose;
    const uint64_t event_time_ms = goose.event_time_seconds * 1000ULL;
    if (now_unix_ms >= event_time_ms) {
      const uint64_t age_ms = now_unix_ms - event_time_ms;
      if (age_ms > static_cast<uint64_t>(goose.time_allowed_to_live_ms)) {
        return reject(RejectReason::StaleTtl,
                      "frame age exceeds timeAllowedToLive");
      }
    }
  }

  if (frame.kind == FrameKind::Goose) {
    const GooseFields& goose = frame.goose;
    const GooseChannelKey channel{frame.app_id, goose.gocb_ref};

    if (goose.simulation && !policy_.allow_simulation &&
        authorized_simulation_channels_.find(channel) ==
            authorized_simulation_channels_.end()) {
      return reject(RejectReason::SimulationForbidden,
                    "simulation=true is not authorized for this GOOSE control block");
    }

    const auto state_it = goose_states_.find(channel);
    if (state_it != goose_states_.end() && state_it->second.initialized) {
      const GooseReplayState& state = state_it->second;
      if (goose.st_num < state.last_st_num) {
        return reject(RejectReason::GooseStateRollback,
                      "stNum is lower than the last accepted GOOSE state");
      }
      if (goose.st_num == state.last_st_num) {
        if (goose.sq_num <= state.last_sq_num) {
          return reject(RejectReason::GooseSequenceRepeat,
                        "sqNum is not greater than the last sequence number");
        }
      } else if (goose.sq_num != 0) {
        return reject(RejectReason::GooseSequenceResetRequired,
                      "sqNum must reset to zero when stNum advances");
      }
    }

    GooseReplayState& state = goose_states_[channel];
    state.initialized = true;
    state.last_st_num = goose.st_num;
    state.last_sq_num = goose.sq_num;
    state.last_key_id = key_id;
    state.last_accepted_time_ms = now_unix_ms;
  } else {
    const SvFields& sv = frame.sv;
    const SvChannelKey channel{frame.app_id, sv.sv_id};

    uint32_t modulus = policy_.default_sv_cycle_modulus;
    const auto modulus_it = sv_moduli_.find(channel);
    if (modulus_it != sv_moduli_.end()) {
      modulus = modulus_it->second;
    }
    if (modulus == 0) {
      return reject(RejectReason::ParseError, "SV cycle modulus must be non-zero");
    }

    if (policy_.enforce_sv_modulus && sv.smp_cnt >= modulus) {
      return reject(RejectReason::SvCountOutOfRange,
                    "smpCnt is outside the configured 0..modulus-1 cycle space");
    }

    const auto state_it = sv_states_.find(channel);
    if (state_it != sv_states_.end() && state_it->second.initialized) {
      const SvReplayState& state = state_it->second;
      const uint32_t forward_distance =
          (sv.smp_cnt + modulus - state.last_smp_cnt) % modulus;
      if (forward_distance == 0) {
        return reject(RejectReason::SvSequenceReplay, "duplicate SV smpCnt");
      }
      if (forward_distance > policy_.sv_max_forward_gap) {
        return reject(RejectReason::SvSequenceReplay,
                      "SV smpCnt is an old cycle, reordered, or beyond the replay window");
      }
    }

    SvReplayState& state = sv_states_[channel];
    if (!state.initialized) {
      state.cycle_modulus = modulus;
      state.wrap_count = 0;
    } else if (sv.smp_cnt < state.last_smp_cnt) {
      ++state.wrap_count;
    }
    state.initialized = true;
    state.cycle_modulus = modulus;
    state.last_smp_cnt = sv.smp_cnt;
    state.last_conf_rev = sv.conf_rev;
  }

  outcome.accepted = true;
  outcome.reason = RejectReason::None;
  outcome.message = "frame authenticated and accepted";
  return outcome;
}

void SecureFrameGateway::resetReplayState() {
  std::lock_guard<std::mutex> lock(mutex_);
  goose_states_.clear();
  sv_states_.clear();
}

void SecureFrameGateway::setSvCycleModulus(uint16_t app_id, const std::string& sv_id,
                                           uint32_t modulus) {
  if (modulus < 2) {
    throw std::invalid_argument("SV cycle modulus must be at least 2");
  }
  std::lock_guard<std::mutex> lock(mutex_);
  sv_moduli_[SvChannelKey{app_id, sv_id}] = modulus;
}

void SecureFrameGateway::authorizeSimulationChannel(uint16_t app_id,
                                                    const std::string& gocb_ref) {
  std::lock_guard<std::mutex> lock(mutex_);
  authorized_simulation_channels_.insert(GooseChannelKey{app_id, gocb_ref});
}

void SecureFrameGateway::clearAuthorizedSimulationChannels() {
  std::lock_guard<std::mutex> lock(mutex_);
  authorized_simulation_channels_.clear();
}

std::map<GooseChannelKey, GooseReplayState> SecureFrameGateway::gooseStatesSnapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return goose_states_;
}

std::map<SvChannelKey, SvReplayState> SecureFrameGateway::svStatesSnapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return sv_states_;
}

}  // namespace iec62351_6
