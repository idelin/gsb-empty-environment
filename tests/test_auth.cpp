#include <algorithm>
#include <cstring>
#include <memory>
#include <string>

#include "gsb/auth/gsb_auth.hpp"
#include "test_util.hpp"

using namespace gsb::auth;

namespace {

Bytes testSharedKey() { return hexToBytes("00112233445566778899aabbccddeeff"); }

bool nonceIsZero(const Nonce& nonce) {
  for (std::uint8_t byte : nonce) {
    if (byte != 0) return false;
  }
  return true;
}

// RNG that always emits a caller-chosen 16-byte nonce (plus repeating bytes).
class FixedRng : public IRng {
public:
  explicit FixedRng(const Nonce& nonce) : nonce_(nonce) {}
  void generate(std::uint8_t* output, std::size_t length) override {
    for (std::size_t i = 0; i < length; ++i) {
      output[i] = nonce_[i % kNonceSize];
    }
  }

private:
  Nonce nonce_;
};

PeerConfig makeConfig(const std::string& local, const std::string& peer,
                      FrameCodec codec, std::shared_ptr<IRng> rng,
                      std::shared_ptr<IClock> clock, Bytes key = testSharedKey(),
                      std::uint64_t ttl_ms = 30000) {
  PeerConfig config;
  config.local_id = local;
  config.peer_id = peer;
  config.shared_key = std::move(key);
  config.codec = codec;
  config.frame_ttl_ms = ttl_ms;
  config.future_skew_ms = 5000;
  config.rng = std::move(rng);
  config.clock = std::move(clock);
  return config;
}

struct Pair {
  std::shared_ptr<FakeClock> clock = std::make_shared<FakeClock>(1700000000000ULL);
  std::shared_ptr<DeterministicRng> rng_a =
      std::make_shared<DeterministicRng>(0xA11CEULL);
  std::shared_ptr<DeterministicRng> rng_b =
      std::make_shared<DeterministicRng>(0xB0B5ULL);
  std::unique_ptr<AuthPeer> a;
  std::unique_ptr<AuthPeer> b;

  Pair(FrameCodec codec, std::uint64_t ttl_ms = 30000,
       std::uint64_t seed_a = 0xA11CEULL, std::uint64_t seed_b = 0xB0B5ULL)
      : clock(std::make_shared<FakeClock>(1700000000000ULL)),
        rng_a(std::make_shared<DeterministicRng>(seed_a)),
        rng_b(std::make_shared<DeterministicRng>(seed_b)) {
    a = std::make_unique<AuthPeer>(
        makeConfig("GW-G01", "DCU-B02", codec, rng_a, clock, testSharedKey(), ttl_ms),
        PeerRole::Initiator);
    b = std::make_unique<AuthPeer>(
        makeConfig("DCU-B02", "GW-G01", codec, rng_b, clock, testSharedKey(), ttl_ms),
        PeerRole::Responder);
  }
};

struct Transcript {
  Bytes f1;
  Bytes f2;
  Bytes f3;
};

// Run the full honest three-message exchange; checks every step succeeds.
Transcript runHonestHandshake(Pair& pair) {
  Transcript transcript;
  auto r1 = pair.a->startInit();
  GSB_CHECK(r1.ok());
  transcript.f1 = r1.take();

  auto r2 = pair.b->handleFrame(transcript.f1);
  GSB_CHECK(r2.ok());
  transcript.f2 = r2.take();
  GSB_CHECK_EQ(static_cast<int>(pair.b->state()),
               static_cast<int>(PeerState::Responding));

  auto r3 = pair.a->handleFrame(transcript.f2);
  GSB_CHECK(r3.ok());
  transcript.f3 = r3.take();
  GSB_CHECK(pair.a->established());

  auto r4 = pair.b->handleFrame(transcript.f3);
  GSB_CHECK(r4.ok());
  GSB_CHECK(pair.b->established());
  return transcript;
}

void test_normal_mutual_authentication(FrameCodec codec) {
  Pair pair(codec);
  Transcript t = runHonestHandshake(pair);

  Result<AuthFrame> d1 = decodeFrame(ByteSpan(t.f1), codec);
  Result<AuthFrame> d2 = decodeFrame(ByteSpan(t.f2), codec);
  Result<AuthFrame> d3 = decodeFrame(ByteSpan(t.f3), codec);
  GSB_CHECK(d1.ok() && d2.ok() && d3.ok());
  if (!d1.ok() || !d2.ok() || !d3.ok()) return;

  GSB_CHECK_EQ(static_cast<int>(d1.value().stage), static_cast<int>(Stage::Init));
  GSB_CHECK_EQ(static_cast<int>(d2.value().stage), static_cast<int>(Stage::Respond));
  GSB_CHECK_EQ(static_cast<int>(d3.value().stage), static_cast<int>(Stage::Confirm));
  GSB_CHECK_EQ(d1.value().initiator_id, "GW-G01");
  GSB_CHECK_EQ(d1.value().responder_id, "DCU-B02");
  GSB_CHECK(!nonceIsZero(d1.value().r_a));

  const SessionInfo* sa = pair.a->session();
  const SessionInfo* sb = pair.b->session();
  GSB_CHECK(sa != nullptr && sb != nullptr);
  if (sa && sb) {
    GSB_CHECK(constantTimeEqual(ByteSpan(sa->session_key), ByteSpan(sb->session_key)));
    GSB_CHECK(constantTimeEqual(ByteSpan(sa->r_a), ByteSpan(sb->r_a)));
    GSB_CHECK(constantTimeEqual(ByteSpan(sa->r_b), ByteSpan(sb->r_b)));
    GSB_CHECK(constantTimeEqual(ByteSpan(sa->responder_to_initiator.enc_key),
                                ByteSpan(sb->responder_to_initiator.enc_key)));
    GSB_CHECK(constantTimeEqual(ByteSpan(sa->initiator_to_responder.enc_key),
                                ByteSpan(sb->initiator_to_responder.enc_key)));
    GSB_CHECK(!constantTimeEqual(ByteSpan(sa->session_key),
                                 ByteSpan(testSharedKey())));
    GSB_CHECK_EQ(sa->initiator_id, "GW-G01");
    GSB_CHECK_EQ(sa->responder_id, "DCU-B02");
  }

  // A second handshake on fresh peers with the same keys yields different
  // session keys because the bilateral nonces are fresh.
  Pair pair2(codec, 30000, 0xDEADBEEFULL, 0xBEEFCAFEULL);
  Transcript t2 = runHonestHandshake(pair2);
  GSB_CHECK(pair.a->session()->session_key != pair2.a->session()->session_key);
  (void)t2;
}

void test_reflection_self_ciphertext(FrameCodec codec) {
  Pair pair(codec);
  Transcript t = runHonestHandshake(pair);

  // Attacker replays initiator A's own step-3 ciphertext block back into A as
  // if it were the responder's step-2 response.
  GSB_CHECK_ERROR(pair.a->handleFrame(t.f3), AuthError::ReflectionDetected);

  // Responder B rejects its own step-2 block reflected as a step-3 message.
  GSB_CHECK_ERROR(pair.b->handleFrame(t.f2), AuthError::ReflectionDetected);

  // Exact replay of A's own step-1 frame is also caught by the ledger.
  GSB_CHECK_ERROR(pair.a->handleFrame(t.f1), AuthError::ReflectionDetected);
}

void test_reflection_cross_session_stale_block(FrameCodec codec) {
  Pair pair(codec);
  Transcript old = runHonestHandshake(pair);
  const Bytes stale_f3 = old.f3;

  pair.a->reset();
  auto new_f1 = pair.a->startInit();
  GSB_CHECK(new_f1.ok());
  GSB_CHECK_EQ(static_cast<int>(pair.a->state()),
               static_cast<int>(PeerState::WaitRespond));

  // The old self-sent ciphertext is still in the bounded reflection ledger
  // after reset and must be rejected in the new session.
  GSB_CHECK_ERROR(pair.a->handleFrame(stale_f3), AuthError::ReflectionDetected);
}

void test_identity_swap_rejected(FrameCodec codec) {
  Pair pair(codec);
  auto f1 = pair.a->startInit();
  GSB_CHECK(f1.ok());
  auto f2 = pair.b->handleFrame(f1.value());
  GSB_CHECK(f2.ok());

  // Swap the responder entity identifier in the cleartext header and re-encode
  // a structurally valid frame. Header identity binding must reject it.
  Result<AuthFrame> frame = decodeFrame(ByteSpan(f2.value()), codec);
  GSB_CHECK(frame.ok());
  AuthFrame swapped = frame.take();
  swapped.responder_id = "DCU-X99";
  Bytes wire = encodeFrame(swapped, codec).take();
  GSB_CHECK_ERROR(pair.a->handleFrame(wire), AuthError::IdentityMismatch);
  GSB_CHECK(!pair.a->established());
  GSB_CHECK_EQ(static_cast<int>(pair.a->state()),
               static_cast<int>(PeerState::Failed));

  // Raw tampering with the sealed block breaks GCM authentication/AAD.
  Pair pair2(codec);
  auto g1 = pair2.a->startInit();
  auto g2 = pair2.b->handleFrame(g1.value());
  GSB_CHECK(g2.ok());
  Bytes tampered = g2.value();
  tampered[tampered.size() - 20] ^= 0x01;
  GSB_CHECK_ERROR(pair2.a->handleFrame(tampered), AuthError::CryptoFailure);
  GSB_CHECK(!pair2.a->established());
}

void test_payload_target_id_substitution(FrameCodec codec) {
  Pair pair(codec);
  auto f1r = pair.a->startInit();
  GSB_CHECK(f1r.ok());
  const Bytes f1 = f1r.take();
  Result<AuthFrame> d1 = decodeFrame(ByteSpan(f1), codec);
  GSB_CHECK(d1.ok());
  const Nonce r_a = d1.value().r_a;

  const Nonce r_b = gsb::test::hexArray<kNonceSize>("112233445566778899aabbccddeeff");
  const std::string id_a = pair.a->config().local_id;
  const std::string id_b = pair.a->config().peer_id;
  const SessionKeyMaterial material =
      deriveSessionKeyMaterial(pair.a->config().shared_key, id_a, id_b, r_a, r_b);

  AuthFrame crafted;
  crafted.version = kProtocolVersion;
  crafted.stage = Stage::Respond;
  crafted.direction = Direction::ResponderToInitiator;
  crafted.initiator_id = id_a;
  crafted.responder_id = id_b;
  crafted.timestamp_ms = pair.clock->nowMs();
  crafted.r_a = r_a;
  crafted.r_b = r_b;

  // GCM is valid under the correct keys, but the encrypted payload claims the
  // message targets a different entity: identifier substitution must fail.
  StepPayload inner;
  inner.direction = Direction::ResponderToInitiator;
  inner.target_id = "GW-OTHER";
  inner.r_a = r_a;
  inner.r_b = r_b;
  inner.confirm = computeKeyConfirmation(
      material.responder_to_initiator.mac_key, Direction::ResponderToInitiator,
      "GW-OTHER", id_a, id_b, r_a, r_b);
  const Bytes plain = encodeStepPayload(inner).take();
  const Bytes aad = buildAad(crafted);
  auto sealed = gcmSeal(material.responder_to_initiator.enc_key,
                        material.responder_to_initiator.gcm_iv, aad, plain);
  GSB_CHECK(sealed.ok());
  crafted.sealed = sealed.take();
  const Bytes wire = encodeFrame(crafted, codec).take();

  GSB_CHECK_ERROR(pair.a->handleFrame(wire), AuthError::IdentityMismatch);
  GSB_CHECK(pair.a->session() == nullptr);
}

void test_unknown_key_share_cross_key_rejected(FrameCodec codec) {
  Pair honest(codec);
  Transcript t = runHonestHandshake(honest);

  // An impostor reuses the exact same entity identifiers but a different
  // long-term key, and its challenge nonce is forced to the captured rA so
  // that only the key association differs (unknown-key-share confusion).
  Result<AuthFrame> d1 = decodeFrame(ByteSpan(t.f1), codec);
  GSB_CHECK(d1.ok());
  const Nonce captured_r_a = d1.value().r_a;
  auto fixed_rng = std::make_shared<FixedRng>(captured_r_a);
  auto clock = std::make_shared<FakeClock>(1700000000000ULL);
  PeerConfig impostor_cfg =
      makeConfig("GW-G01", "DCU-B02", codec, fixed_rng, clock,
                 hexToBytes("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"), 30000);
  AuthPeer impostor(impostor_cfg, PeerRole::Initiator);
  auto if1 = impostor.startInit();
  GSB_CHECK(if1.ok());

  // Feed the honest responder's step-2 (sealed under the real shared key).
  GSB_CHECK_ERROR(impostor.handleFrame(t.f2), AuthError::CryptoFailure);
  GSB_CHECK(!impostor.established());
  GSB_CHECK(impostor.session() == nullptr);
}

void test_expired_and_future_frames_rejected(FrameCodec codec) {
  // Expired step 1 at the responder.
  {
    Pair pair(codec);
    auto f1 = pair.a->startInit();
    GSB_CHECK(f1.ok());
    pair.clock->advance(31000);  // beyond frame_ttl_ms (30000)
    GSB_CHECK_ERROR(pair.b->handleFrame(f1.value()), AuthError::TimestampExpired);
  }

  // Future-dated step 1 (clock moved backwards beyond skew).
  {
    Pair pair(codec);
    auto f1 = pair.a->startInit();  // stamped at 1700000000000
    GSB_CHECK(f1.ok());
    pair.clock->set(1700000000000ULL - 100000);
    GSB_CHECK_ERROR(pair.b->handleFrame(f1.value()), AuthError::TimestampFuture);
  }

  // Expired step 2 while the initiator is still waiting.
  {
    Pair pair(codec);
    auto f1 = pair.a->startInit();
    auto f2 = pair.b->handleFrame(f1.value());
    GSB_CHECK(f2.ok());
    pair.clock->advance(31000);
    GSB_CHECK_ERROR(pair.a->handleFrame(f2.value()), AuthError::TimestampExpired);
    GSB_CHECK_EQ(static_cast<int>(pair.a->state()),
                 static_cast<int>(PeerState::Failed));
  }
}

void test_duplicate_nonce_replay_rejected(FrameCodec codec) {
  Pair pair(codec);
  auto f1 = pair.a->startInit();
  GSB_CHECK(f1.ok());
  auto first = pair.b->handleFrame(f1.value());
  GSB_CHECK(first.ok());

  // Replaying the same step-1 challenge must hit the nonce cache.
  GSB_CHECK_ERROR(pair.b->handleFrame(f1.value()), AuthError::DuplicateNonce);
  GSB_CHECK_EQ(static_cast<int>(pair.b->state()),
               static_cast<int>(PeerState::Responding));

  // Replaying an old session's step 2 into a fresh initiator session fails the
  // bilateral nonce binding (rA mismatch). Uses an independent pair so the
  // state machines stay in the expected phases.
  Pair old_pair(codec);
  Transcript old = runHonestHandshake(old_pair);
  old_pair.a->reset();
  auto fresh_f1 = old_pair.a->startInit();
  GSB_CHECK(fresh_f1.ok());
  GSB_CHECK_ERROR(old_pair.a->handleFrame(old.f2), AuthError::ChallengeMismatch);
}

void test_replay_cache_unit() {
  ReplayCache cache(4);
  Nonce nonce{};
  for (std::size_t i = 0; i < kNonceSize; ++i) nonce[i] = static_cast<std::uint8_t>(i + 1);
  GSB_CHECK(cache.checkAndInsert(nonce, 0, 1000));
  GSB_CHECK(!cache.checkAndInsert(nonce, 500, 1000));
  GSB_CHECK(cache.checkAndInsert(nonce, 1500, 1000));  // expired -> fresh
  GSB_CHECK_EQ(cache.size(), 1u);

  for (int i = 0; i < 6; ++i) {
    Nonce n{};
    n[0] = static_cast<std::uint8_t>(i);
    cache.insert(n, 100000 + i);
  }
  GSB_CHECK(cache.size() <= 4u);  // bounded FIFO
}

void test_key_confirmation_failure_rollback_initiator(FrameCodec codec) {
  Pair pair(codec);
  auto f1r = pair.a->startInit();
  GSB_CHECK(f1r.ok());
  const Bytes f1 = f1r.take();
  const Nonce r_a = decodeFrame(ByteSpan(f1), codec).value().r_a;
  const Nonce r_b = gsb::test::hexArray<kNonceSize>("abcdef0123456789abcdef0123456789");

  const std::string id_a = pair.a->config().local_id;
  const std::string id_b = pair.a->config().peer_id;
  const SessionKeyMaterial material =
      deriveSessionKeyMaterial(pair.a->config().shared_key, id_a, id_b, r_a, r_b);

  AuthFrame crafted;
  crafted.stage = Stage::Respond;
  crafted.direction = Direction::ResponderToInitiator;
  crafted.initiator_id = id_a;
  crafted.responder_id = id_b;
  crafted.timestamp_ms = pair.clock->nowMs();
  crafted.r_a = r_a;
  crafted.r_b = r_b;

  // Correct AEAD sealing but a corrupted/zero key-confirmation tag.
  StepPayload inner;
  inner.direction = Direction::ResponderToInitiator;
  inner.target_id = id_a;  // correctly addressed to the initiator
  inner.r_a = r_a;
  inner.r_b = r_b;
  inner.confirm.fill(0x00);
  const Bytes plain = encodeStepPayload(inner).take();
  auto sealed = gcmSeal(material.responder_to_initiator.enc_key,
                        material.responder_to_initiator.gcm_iv, buildAad(crafted),
                        plain);
  GSB_CHECK(sealed.ok());
  crafted.sealed = sealed.take();
  const Bytes wire = encodeFrame(crafted, codec).take();

  GSB_CHECK_ERROR(pair.a->handleFrame(wire), AuthError::KeyConfirmationFailed);
  GSB_CHECK_EQ(static_cast<int>(pair.a->state()),
               static_cast<int>(PeerState::Failed));
  GSB_CHECK(!pair.a->established());
  GSB_CHECK(pair.a->session() == nullptr);
  GSB_CHECK_EQ(static_cast<int>(pair.a->lastError()),
               static_cast<int>(AuthError::KeyConfirmationFailed));

  // Rollback recovery: reset and complete an honest handshake with the same
  // (still idle) responder peer.
  pair.a->reset();
  auto recovered_f1 = pair.a->startInit();
  GSB_CHECK(recovered_f1.ok());
  auto recovered_f2 = pair.b->handleFrame(recovered_f1.value());
  GSB_CHECK(recovered_f2.ok());
  auto recovered_f3 = pair.a->handleFrame(recovered_f2.value());
  GSB_CHECK(recovered_f3.ok());
  auto done = pair.b->handleFrame(recovered_f3.value());
  GSB_CHECK(done.ok());
  GSB_CHECK(pair.a->established() && pair.b->established());
}

void test_key_confirmation_failure_rollback_responder(FrameCodec codec) {
  Pair pair(codec);
  auto f1 = pair.a->startInit();
  auto f2 = pair.b->handleFrame(f1.value());
  GSB_CHECK(f2.ok());

  Result<AuthFrame> d2 = decodeFrame(ByteSpan(f2.value()), codec);
  GSB_CHECK(d2.ok());
  const Nonce r_a = d2.value().r_a;
  const Nonce r_b = d2.value().r_b;
  const std::string id_a = pair.b->config().peer_id;  // GW-G01
  const std::string id_b = pair.b->config().local_id;  // DCU-B02
  const SessionKeyMaterial material =
      deriveSessionKeyMaterial(pair.b->config().shared_key, id_a, id_b, r_a, r_b);

  AuthFrame crafted;
  crafted.stage = Stage::Confirm;
  crafted.direction = Direction::InitiatorToResponder;
  crafted.initiator_id = id_a;
  crafted.responder_id = id_b;
  crafted.timestamp_ms = pair.clock->nowMs();
  crafted.r_a = r_a;
  crafted.r_b = r_b;

  StepPayload inner;
  inner.direction = Direction::InitiatorToResponder;
  inner.target_id = id_b;
  inner.r_a = r_a;
  inner.r_b = r_b;
  inner.confirm.fill(0xFF);  // wrong confirmation tag
  const Bytes plain = encodeStepPayload(inner).take();
  auto sealed = gcmSeal(material.initiator_to_responder.enc_key,
                        material.initiator_to_responder.gcm_iv, buildAad(crafted),
                        plain);
  GSB_CHECK(sealed.ok());
  crafted.sealed = sealed.take();
  const Bytes wire = encodeFrame(crafted, codec).take();

  GSB_CHECK_ERROR(pair.b->handleFrame(wire), AuthError::KeyConfirmationFailed);
  GSB_CHECK_EQ(static_cast<int>(pair.b->state()),
               static_cast<int>(PeerState::Failed));
  GSB_CHECK(pair.b->session() == nullptr);

  // A fresh pair completes the protocol normally after the rolled-back session.
  Pair fresh(codec);
  Transcript t = runHonestHandshake(fresh);
  GSB_CHECK(fresh.a->established() && fresh.b->established());
  (void)t;
}

void test_state_machine_rejects_abnormal_frames(FrameCodec codec) {
  Pair pair(codec);
  auto f1 = pair.a->startInit();
  GSB_CHECK(f1.ok());
  const Bytes good_f1 = f1.value();

  const Bytes blobs[] = {
      Bytes{},
      Bytes{0x47},
      Bytes{0x47, 0x53, 0x42},
      Bytes(good_f1.data(), good_f1.data() + good_f1.size() / 2),  // truncated
      Bytes(good_f1.data(),
            good_f1.data() + std::min<std::size_t>(8, good_f1.size())),
  };
  for (const Bytes& blob : blobs) {
    auto result = pair.b->handleFrame(blob);
    GSB_CHECK(!result.ok());
    GSB_CHECK(result.error() != AuthError::Ok);
  }

  Bytes trailing = good_f1;
  trailing.insert(trailing.end(), 32, 0x00);
  GSB_CHECK(!pair.b->handleFrame(trailing).ok());
  GSB_CHECK(!pair.b->established());

  // Garbage with valid TLV magic but nonsensical content.
  Bytes garbage(64, 0x7F);
  garbage[0] = 'G';
  garbage[1] = 'S';
  garbage[2] = 'B';
  garbage[3] = codec == FrameCodec::Tlv ? 'T' : 'F';
  GSB_CHECK(!pair.b->handleFrame(garbage).ok());
}

void test_codec_parameter_matrix() {
  for (FrameCodec codec : {FrameCodec::Fixed, FrameCodec::Tlv}) {
    test_normal_mutual_authentication(codec);
    test_reflection_self_ciphertext(codec);
    test_reflection_cross_session_stale_block(codec);
    test_identity_swap_rejected(codec);
    test_payload_target_id_substitution(codec);
    test_unknown_key_share_cross_key_rejected(codec);
    test_expired_and_future_frames_rejected(codec);
    test_duplicate_nonce_replay_rejected(codec);
    test_key_confirmation_failure_rollback_initiator(codec);
    test_key_confirmation_failure_rollback_responder(codec);
    test_state_machine_rejects_abnormal_frames(codec);
  }
  test_replay_cache_unit();
}

}  // namespace

int main() {
  GSB_RUN(test_codec_parameter_matrix);
  return gsb::test::runSummary("test_auth");
}
