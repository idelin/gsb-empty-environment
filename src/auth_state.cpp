#include "gsb/auth/auth_state.hpp"

#include <cstring>

namespace gsb::auth {

namespace {

AuthError validateConfig(const PeerConfig& config) {
  if (!validEntityId(config.local_id) || !validEntityId(config.peer_id)) {
    return AuthError::InvalidConfig;
  }
  if (config.shared_key.empty() || config.shared_key.size() > 256) {
    return AuthError::InvalidConfig;
  }
  if (config.frame_ttl_ms == 0) {
    return AuthError::InvalidConfig;
  }
  if (config.codec != FrameCodec::Fixed && config.codec != FrameCodec::Tlv) {
    return AuthError::InvalidConfig;
  }
  return AuthError::Ok;
}

bool isZeroNonce(const Nonce& nonce) {
  for (std::uint8_t byte : nonce) {
    if (byte != 0) {
      return false;
    }
  }
  return true;
}

bool sameNonce(const Nonce& a, const Nonce& b) {
  return std::memcmp(a.data(), b.data(), kNonceSize) == 0;
}

}  // namespace

AuthPeer::AuthPeer(PeerConfig config, PeerRole role)
    : config_(std::move(config)),
      role_(role),
      replay_cache_(config_.cache_capacity),
      reflection_ledger_(config_.cache_capacity > 0 ? config_.cache_capacity : 32) {}

void AuthPeer::reset() {
  state_ = PeerState::Idle;
  last_error_ = AuthError::Ok;
  established_ = false;
  pending_ = PendingSession{};
  session_ = SessionInfo{};
  // replay_cache_ and reflection_ledger_ intentionally survive reset():
  // replay/reflection defense must not be bypassed by restarting a session.
}

void AuthPeer::rollback(AuthError error) {
  last_error_ = error;
  state_ = PeerState::Failed;
  established_ = false;
  pending_ = PendingSession{};
  session_ = SessionInfo{};
}

void AuthPeer::rememberOutbound(const Bytes& frame_bytes) {
  reflection_ledger_.remember(ByteSpan(frame_bytes));
}

bool AuthPeer::pendingNonces(Nonce& r_a, Nonce& r_b) const {
  r_a = pending_.r_a;
  r_b = pending_.r_b;
  return state_ == PeerState::WaitRespond || state_ == PeerState::Responding;
}

AuthError AuthPeer::checkTimestampWindow(std::uint64_t timestamp_ms) const {
  const std::uint64_t now = clock()->nowMs();
  if (timestamp_ms > now + config_.future_skew_ms) {
    return AuthError::TimestampFuture;
  }
  if (now > timestamp_ms + config_.frame_ttl_ms) {
    return AuthError::TimestampExpired;
  }
  return AuthError::Ok;
}

Result<Bytes> AuthPeer::startInit() {
  if (const AuthError config_error = validateConfig(config_);
      config_error != AuthError::Ok) {
    last_error_ = config_error;
    return config_error;
  }
  if (role_ != PeerRole::Initiator) {
    last_error_ = AuthError::InvalidState;
    return AuthError::InvalidState;
  }
  if (state_ != PeerState::Idle && state_ != PeerState::Failed) {
    last_error_ = AuthError::InvalidState;
    return AuthError::InvalidState;
  }

  auto rng_source = rng();
  Nonce r_a{};
  for (int attempt = 0; attempt < 4 && isZeroNonce(r_a); ++attempt) {
    rng_source->generate(r_a.data(), kNonceSize);
  }
  if (isZeroNonce(r_a)) {
    last_error_ = AuthError::RngFailure;
    return AuthError::RngFailure;
  }

  const std::uint64_t now = clock()->nowMs();
  AuthFrame frame;
  frame.version = kProtocolVersion;
  frame.stage = Stage::Init;
  frame.direction = Direction::InitiatorToResponder;
  frame.initiator_id = config_.local_id;
  frame.responder_id = config_.peer_id;
  frame.timestamp_ms = now;
  frame.r_a = r_a;

  Result<Bytes> encoded = encodeFrame(frame, config_.codec);
  if (!encoded.ok()) {
    last_error_ = encoded.error();
    return encoded.error();
  }

  pending_ = PendingSession{};
  pending_.r_a = r_a;
  pending_.initiator_id = config_.local_id;
  pending_.responder_id = config_.peer_id;
  pending_.created_at_ms = now;

  state_ = PeerState::WaitRespond;
  last_error_ = AuthError::Ok;
  established_ = false;
  rememberOutbound(encoded.value());
  return encoded;
}

Result<Bytes> AuthPeer::handleFrame(ByteSpan frame_bytes) {
  if (const AuthError config_error = validateConfig(config_);
      config_error != AuthError::Ok) {
    last_error_ = config_error;
    return config_error;
  }

  // 1) Exact self-reflection ledger: a byte-identical replay of a frame this
  //    peer itself emitted is the canonical reflection attack.
  if (reflection_ledger_.contains(frame_bytes)) {
    last_error_ = AuthError::ReflectionDetected;
    return AuthError::ReflectionDetected;
  }

  Result<AuthFrame> decoded = decodeFrame(frame_bytes, config_.codec);
  if (!decoded.ok()) {
    last_error_ = decoded.error();
    return decoded.error();
  }
  const AuthFrame& frame = decoded.value();

  if (role_ == PeerRole::Initiator) {
    // The initiator only accepts step 2. Any stage it itself emits (step 1 or
    // step 3) presented back as a response is a reflection/role confusion.
    if (frame.stage == Stage::Init || frame.stage == Stage::Confirm) {
      last_error_ = AuthError::ReflectionDetected;
      return AuthError::ReflectionDetected;
    }
    if (frame.stage != Stage::Respond) {
      last_error_ = AuthError::UnexpectedStage;
      return AuthError::UnexpectedStage;
    }
    return handleStep2(frame);
  }

  // Responder side.
  if (frame.stage == Stage::Respond) {
    // Step 2 is the block the responder itself emits; reflected back as a
    // step 3 candidate it is a reflection attack.
    last_error_ = AuthError::ReflectionDetected;
    return AuthError::ReflectionDetected;
  }
  if (frame.stage == Stage::Init) {
    return handleStep1(frame);
  }
  if (frame.stage == Stage::Confirm) {
    return handleStep3(frame);
  }
  last_error_ = AuthError::InvalidStage;
  return AuthError::InvalidStage;
}

Result<Bytes> AuthPeer::sealStep(const AuthFrame& outer, Direction direction,
                                const std::string& target_id, const Nonce& r_a,
                                const Nonce& r_b, const DirectionKeys& keys) {
  StepPayload payload;
  payload.direction = direction;
  payload.target_id = target_id;
  payload.r_a = r_a;
  payload.r_b = r_b;
  payload.confirm = computeKeyConfirmation(
      keys.mac_key, direction, target_id, outer.initiator_id,
      outer.responder_id, r_a, r_b);

  Result<Bytes> plaintext = encodeStepPayload(payload);
  if (!plaintext.ok()) {
    return plaintext.error();
  }
  const Bytes aad = buildAad(outer);
  return gcmSeal(ByteSpan(keys.enc_key), ByteSpan(keys.gcm_iv),
                 ByteSpan(aad), ByteSpan(plaintext.value()));
}

Result<StepPayload> AuthPeer::openStep(const AuthFrame& outer, Direction direction,
                                     const Nonce& r_a, const Nonce& r_b,
                                     const DirectionKeys& keys) {
  const Bytes aad = buildAad(outer);
  Result<Bytes> plaintext =
      gcmOpen(ByteSpan(keys.enc_key), ByteSpan(keys.gcm_iv),
              ByteSpan(aad), ByteSpan(outer.sealed));
  if (!plaintext.ok()) {
    return plaintext.error();
  }

  Result<StepPayload> payload = decodeStepPayload(ByteSpan(plaintext.value()));
  if (!payload.ok()) {
    return payload.error();
  }
  const StepPayload& inner = payload.value();

  if (inner.direction != direction) {
    return AuthError::DirectionMismatch;
  }
  if (!sameNonce(inner.r_a, r_a) || !sameNonce(inner.r_b, r_b)) {
    return AuthError::ChallengeMismatch;
  }
  // The encrypted payload must be addressed to THIS entity. Binding the target
  // id inside the ciphertext defeats identifier substitution / unknown-key-share
  // confusion even when outer header ids are well formed.
  if (inner.target_id != config_.local_id) {
    return AuthError::IdentityMismatch;
  }

  const ConfirmTag expected_confirm = computeKeyConfirmation(
      keys.mac_key, direction, config_.local_id, outer.initiator_id,
      outer.responder_id, r_a, r_b);
  if (!constantTimeEqual(ByteSpan(expected_confirm), ByteSpan(inner.confirm))) {
    return AuthError::KeyConfirmationFailed;
  }
  return payload;
}

Result<Bytes> AuthPeer::handleStep1(const AuthFrame& frame) {
  if (frame.direction != Direction::InitiatorToResponder) {
    last_error_ = AuthError::DirectionMismatch;
    return AuthError::DirectionMismatch;
  }

  // Identity binding at the cleartext header: the frame must be addressed to
  // this responder and come from the configured initiator peer.
  if (frame.responder_id != config_.local_id ||
      frame.initiator_id != config_.peer_id) {
    last_error_ = AuthError::IdentityMismatch;
    return AuthError::IdentityMismatch;
  }

  if (const AuthError time_error = checkTimestampWindow(frame.timestamp_ms);
      time_error != AuthError::Ok) {
    last_error_ = time_error;
    return time_error;
  }
  if (isZeroNonce(frame.r_a)) {
    last_error_ = AuthError::InvalidNonce;
    return AuthError::InvalidNonce;
  }

  const std::uint64_t now = clock()->nowMs();
  if (!replay_cache_.checkAndInsert(frame.r_a, now, config_.frame_ttl_ms)) {
    last_error_ = AuthError::DuplicateNonce;
    return AuthError::DuplicateNonce;
  }

  auto rng_source = rng();
  Nonce r_b{};
  for (int attempt = 0; attempt < 4 && isZeroNonce(r_b); ++attempt) {
    rng_source->generate(r_b.data(), kNonceSize);
  }
  if (isZeroNonce(r_b)) {
    last_error_ = AuthError::RngFailure;
    return AuthError::RngFailure;
  }

  const SessionKeyMaterial material = deriveSessionKeyMaterial(
      config_.shared_key, frame.initiator_id, frame.responder_id, frame.r_a, r_b);

  AuthFrame reply;
  reply.version = kProtocolVersion;
  reply.stage = Stage::Respond;
  reply.direction = Direction::ResponderToInitiator;
  reply.initiator_id = frame.initiator_id;
  reply.responder_id = frame.responder_id;
  reply.timestamp_ms = now;
  reply.r_a = frame.r_a;
  reply.r_b = r_b;

  Result<Bytes> sealed = sealStep(
      reply, Direction::ResponderToInitiator, frame.initiator_id,
      frame.r_a, r_b, material.responder_to_initiator);
  if (!sealed.ok()) {
    last_error_ = sealed.error();
    return sealed.error();
  }
  reply.sealed = sealed.take();

  Result<Bytes> encoded = encodeFrame(reply, config_.codec);
  if (!encoded.ok()) {
    last_error_ = encoded.error();
    return encoded.error();
  }

  pending_ = PendingSession{};
  pending_.r_a = frame.r_a;
  pending_.r_b = r_b;
  pending_.initiator_id = frame.initiator_id;
  pending_.responder_id = frame.responder_id;
  pending_.created_at_ms = now;

  state_ = PeerState::Responding;
  last_error_ = AuthError::Ok;
  rememberOutbound(encoded.value());
  return encoded;
}

Result<Bytes> AuthPeer::handleStep2(const AuthFrame& frame) {
  if (state_ != PeerState::WaitRespond) {
    last_error_ = AuthError::InvalidState;
    return AuthError::InvalidState;
  }
  if (frame.direction != Direction::ResponderToInitiator) {
    rollback(AuthError::DirectionMismatch);
    return AuthError::DirectionMismatch;
  }
  if (frame.initiator_id != config_.local_id ||
      frame.responder_id != config_.peer_id) {
    rollback(AuthError::IdentityMismatch);
    return AuthError::IdentityMismatch;
  }
  if (const AuthError time_error = checkTimestampWindow(frame.timestamp_ms);
      time_error != AuthError::Ok) {
    rollback(time_error);
    return time_error;
  }
  if (isZeroNonce(frame.r_b)) {
    rollback(AuthError::InvalidNonce);
    return AuthError::InvalidNonce;
  }
  if (!sameNonce(frame.r_a, pending_.r_a)) {
    rollback(AuthError::ChallengeMismatch);
    return AuthError::ChallengeMismatch;
  }

  const std::uint64_t now = clock()->nowMs();
  if (!replay_cache_.checkAndInsert(frame.r_b, now, config_.frame_ttl_ms)) {
    rollback(AuthError::DuplicateNonce);
    return AuthError::DuplicateNonce;
  }

  const SessionKeyMaterial material = deriveSessionKeyMaterial(
      config_.shared_key, config_.local_id, config_.peer_id,
      pending_.r_a, frame.r_b);

  Result<StepPayload> opened = openStep(
      frame, Direction::ResponderToInitiator, pending_.r_a, frame.r_b,
      material.responder_to_initiator);
  if (!opened.ok()) {
    rollback(opened.error());  // includes KeyConfirmationFailed -> full rollback
    return opened.error();
  }

  // Initiator has authenticated the responder: build and seal step 3.
  const std::uint64_t confirm_now = clock()->nowMs();
  AuthFrame confirm_frame;
  confirm_frame.version = kProtocolVersion;
  confirm_frame.stage = Stage::Confirm;
  confirm_frame.direction = Direction::InitiatorToResponder;
  confirm_frame.initiator_id = config_.local_id;
  confirm_frame.responder_id = config_.peer_id;
  confirm_frame.timestamp_ms = confirm_now;
  confirm_frame.r_a = pending_.r_a;
  confirm_frame.r_b = frame.r_b;

  Result<Bytes> sealed3 = sealStep(
      confirm_frame, Direction::InitiatorToResponder, config_.peer_id,
      pending_.r_a, frame.r_b, material.initiator_to_responder);
  if (!sealed3.ok()) {
    rollback(sealed3.error());
    return sealed3.error();
  }
  confirm_frame.sealed = sealed3.take();

  Result<Bytes> encoded3 = encodeFrame(confirm_frame, config_.codec);
  if (!encoded3.ok()) {
    rollback(encoded3.error());
    return encoded3.error();
  }

  session_ = SessionInfo{};
  session_.session_key = material.session_key;
  session_.initiator_id = config_.local_id;
  session_.responder_id = config_.peer_id;
  session_.r_a = pending_.r_a;
  session_.r_b = frame.r_b;
  session_.established_at_ms = confirm_now;
  session_.responder_to_initiator = material.responder_to_initiator;
  session_.initiator_to_responder = material.initiator_to_responder;

  established_ = true;
  state_ = PeerState::Established;
  last_error_ = AuthError::Ok;
  rememberOutbound(encoded3.value());
  return encoded3;
}

Result<Bytes> AuthPeer::handleStep3(const AuthFrame& frame) {
  if (state_ != PeerState::Responding) {
    last_error_ = AuthError::InvalidState;
    return AuthError::InvalidState;
  }
  if (frame.direction != Direction::InitiatorToResponder) {
    rollback(AuthError::DirectionMismatch);
    return AuthError::DirectionMismatch;
  }
  if (frame.initiator_id != config_.peer_id ||
      frame.responder_id != config_.local_id) {
    rollback(AuthError::IdentityMismatch);
    return AuthError::IdentityMismatch;
  }
  if (const AuthError time_error = checkTimestampWindow(frame.timestamp_ms);
      time_error != AuthError::Ok) {
    rollback(time_error);
    return time_error;
  }
  if (!sameNonce(frame.r_a, pending_.r_a) || !sameNonce(frame.r_b, pending_.r_b)) {
    rollback(AuthError::ChallengeMismatch);
    return AuthError::ChallengeMismatch;
  }

  const SessionKeyMaterial material = deriveSessionKeyMaterial(
      config_.shared_key, pending_.initiator_id, pending_.responder_id,
      pending_.r_a, pending_.r_b);

  Result<StepPayload> opened = openStep(
      frame, Direction::InitiatorToResponder, pending_.r_a, pending_.r_b,
      material.initiator_to_responder);
  if (!opened.ok()) {
    rollback(opened.error());  // key confirmation failure discards the session
    return opened.error();
  }

  const std::uint64_t now = clock()->nowMs();
  replay_cache_.insert(pending_.r_b, now + config_.frame_ttl_ms);

  session_ = SessionInfo{};
  session_.session_key = material.session_key;
  session_.initiator_id = pending_.initiator_id;
  session_.responder_id = pending_.responder_id;
  session_.r_a = pending_.r_a;
  session_.r_b = pending_.r_b;
  session_.established_at_ms = now;
  session_.responder_to_initiator = material.responder_to_initiator;
  session_.initiator_to_responder = material.initiator_to_responder;

  established_ = true;
  state_ = PeerState::Established;
  last_error_ = AuthError::Ok;
  return Bytes{};  // step 3 is the final message; no reply
}

}  // namespace gsb::auth
