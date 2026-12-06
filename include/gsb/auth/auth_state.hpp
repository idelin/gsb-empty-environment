#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "gsb/auth/error.hpp"
#include "gsb/auth/frames.hpp"
#include "gsb/auth/kdf.hpp"
#include "gsb/auth/replay_cache.hpp"
#include "gsb/auth/rng_clock.hpp"

namespace gsb::auth {

// Static configuration for one authentication endpoint.
struct PeerConfig {
  std::string local_id;                 // this entity's identifier
  std::string peer_id;                 // expected identifier of the remote entity
  Bytes shared_key;                    // long-term symmetric key (16+ bytes)
  FrameCodec codec = FrameCodec::Fixed; // wire encoding used by this peer
  std::uint64_t frame_ttl_ms = 30000;  // accepted age of an incoming frame
  std::uint64_t future_skew_ms = 5000; // tolerated clock skew into the future
  std::size_t cache_capacity = 256;    // replay/Reflection cache bound
  std::shared_ptr<IRng> rng;           // null -> SystemRng
  std::shared_ptr<IClock> clock;       // null -> SystemClock
};

enum class PeerRole : std::uint8_t { Initiator, Responder };

enum class PeerState : std::uint8_t {
  Idle,        // no active session
  WaitRespond, // initiator: step 1 sent, awaiting step 2
  Responding,  // responder: step 1 accepted, step 2 sent, awaiting step 3
  Established, // mutual authentication complete, session keys available
  Failed       // last handshake failed and pending material was rolled back
};

struct SessionInfo {
  std::array<std::uint8_t, 32> session_key{};
  std::string initiator_id;
  std::string responder_id;
  Nonce r_a{};
  Nonce r_b{};
  std::uint64_t established_at_ms = 0;
  DirectionKeys responder_to_initiator; // key material protecting step 2
  DirectionKeys initiator_to_responder; // key material protecting step 3
};

// Three-pass mutual authentication state machine implementing the ISO/IEC
// 11770-2 Mechanism 6 shape (bilateral nonce contribution + key confirmation).
//
// Usage (initiator A <-> responder B):
//   A: auto f1 = a.startInit();                 // send f1 to B
//   B: auto f2 = b.handleFrame(f1);             // reply f2 to A
//   A: auto f3 = a.handleFrame(f2);             // reply f3 to B (A established)
//   B: auto done = b.handleFrame(f3);           // B established, empty reply
//
// The machine is single-session: call reset() before starting another session.
// Replay/reflection caches are security state and survive reset().
class AuthPeer {
public:
  AuthPeer(PeerConfig config, PeerRole role);

  const PeerConfig& config() const noexcept { return config_; }
  PeerRole role() const noexcept { return role_; }
  PeerState state() const noexcept { return state_; }
  AuthError lastError() const noexcept { return last_error_; }
  bool established() const noexcept { return state_ == PeerState::Established; }
  const SessionInfo* session() const noexcept {
    return established_ ? &session_ : nullptr;
  }

  // Initiator only: generate rA and encode step 1.
  Result<Bytes> startInit();

  // Feed one raw wire frame. The expected stage depends on role/state; the
  // returned bytes are the reply frame (empty vector for the responder's
  // final step 3 acceptance).
  Result<Bytes> handleFrame(ByteSpan frame_bytes);

  // Discard pending/session key material and return to Idle. Replay and
  // reflection ledgers are retained.
  void reset();

  const ReplayCache& replayCache() const noexcept { return replay_cache_; }
  const ReflectionLedger& reflectionLedger() const noexcept { return reflection_ledger_; }

  // Convenience for tests/diagnostics: current pending bilateral nonces.
  bool pendingNonces(Nonce& r_a, Nonce& r_b) const;

private:
  struct PendingSession {
    Nonce r_a{};
    Nonce r_b{};
    std::string initiator_id;
    std::string responder_id;
    std::uint64_t created_at_ms = 0;
  };

  Result<Bytes> handleStep1(const AuthFrame& frame);
  Result<Bytes> handleStep2(const AuthFrame& frame);
  Result<Bytes> handleStep3(const AuthFrame& frame);

  AuthError checkTimestampWindow(std::uint64_t timestamp_ms) const;
  bool isFreshNonce(const Nonce& nonce) const;

  Result<Bytes> sealStep(const AuthFrame& outer, Direction direction,
                         const std::string& target_id, const Nonce& r_a,
                         const Nonce& r_b, const DirectionKeys& keys);
  Result<StepPayload> openStep(const AuthFrame& outer, Direction direction,
                               const Nonce& r_a, const Nonce& r_b,
                               const DirectionKeys& keys);

  void rollback(AuthError error);
  void rememberOutbound(const Bytes& frame_bytes);
  std::shared_ptr<IRng> rng() const { return config_.rng ? config_.rng : defaultRng(); }
  std::shared_ptr<IClock> clock() const {
    return config_.clock ? config_.clock : defaultClock();
  }

  PeerConfig config_;
  PeerRole role_;
  PeerState state_ = PeerState::Idle;
  AuthError last_error_ = AuthError::Ok;

  PendingSession pending_;
  SessionInfo session_;
  bool established_ = false;

  ReplayCache replay_cache_;
  ReflectionLedger reflection_ledger_;
};

}  // namespace gsb::auth
