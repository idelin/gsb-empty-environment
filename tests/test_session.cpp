#include "test_framework.hpp"

#include "nvme_dhchap/nvme_dhchap.hpp"

#include <cstring>

using namespace nvme_dhchap;

namespace {

constexpr std::uint16_t kTid = 0x4242;

const NqnPair kNqns{
    "nqn.2014-08.org.nvmexpress:uuid:11111111-1111-1111-1111-111111111111",
    "nqn.2026-12.example:storage-controller-0"};

Bytes key_bytes(const char* text) {
  return Bytes(reinterpret_cast<const std::uint8_t*>(text),
               reinterpret_cast<const std::uint8_t*>(text) + std::strlen(text));
}

const Bytes kHostKey = key_bytes("host-psk-secret-0123456789");
const Bytes kCtrlKey = key_bytes("controller-psk-secret-abcdef");

Policy strict_policy() {
  Policy policy;
  policy.allowed_hashes = {HashId::Sha256};
  policy.min_hash = HashId::Sha256;
  policy.allowed_dh_groups = {DhGroupId::Ffdhe2048};
  policy.allow_null_dh = false;
  policy.require_mutual = true;
  policy.require_seqnum_increase = true;
  return policy;
}

ControllerConfig strict_controller_config(std::uint32_t challenge_seqnum = 100) {
  ControllerConfig config;
  config.nqns = kNqns;
  config.policy = strict_policy();
  config.seqnum_source = [challenge_seqnum]() { return challenge_seqnum; };
  return config;
}

HostConfig mutual_host_config(std::uint32_t reply_seqnum = 101,
                              std::uint16_t tid = kTid) {
  HostConfig config;
  config.nqns = kNqns;
  config.offered_hashes = {HashId::Sha256};
  config.offered_dh_groups = {DhGroupId::Null, DhGroupId::Ffdhe2048};
  config.sc_c = 0;
  config.mutual = true;
  config.tid_source = [tid]() { return tid; };
  config.seq_source = [reply_seqnum]() { return reply_seqnum; };
  return config;
}

// Constructs an AUTH_Reply wire message with full control over C2, the
// transcript NQNs/SC_C and the Reply seqnum, while computing a genuinely
// valid R for the supplied Challenge (used by attack mutations).
Bytes craft_reply(SoftwareCryptoProvider& crypto,
                  const ChallengeMessage& challenge, const NqnPair& nqns,
                  std::uint8_t sc_c, std::uint32_t reply_seqnum,
                  const Bytes& host_key, const Bytes* c2_override = nullptr,
                  std::uint8_t cvalid = 1) {
  const HashId hash = challenge.hash_id;
  const DhGroupId group = challenge.dh_group_id;
  const std::uint8_t hl = challenge.hl;

  Bytes host_public;
  Bytes dhv;
  if (group != DhGroupId::Null) {
    Bytes host_private = crypto.dh_generate(group, host_public);
    CHECK(!host_private.empty());
    dhv = crypto.dh_shared(group, host_private, challenge.dhv_c);
    CHECK(!dhv.empty());
  }

  Bytes c2;
  if (cvalid) {
    c2 = c2_override ? *c2_override : crypto.random_bytes(hl);
  }

  Bytes ca1 = augment_challenge(crypto, hash, challenge.c1, dhv);
  TranscriptParams params;
  params.hash = hash;
  params.augmented_challenge = ca1;
  params.t_id = challenge.t_id;
  params.sc_c = sc_c;
  params.seqnum = challenge.seqnum; // R binds the Challenge seqnum s1
  params.host_nqn = nqns.host;
  params.controller_nqn = nqns.controller;
  params.direction = Direction::HostToController;
  Bytes response = compute_response(crypto, host_key, params);

  ReplyMessage reply;
  reply.t_id = challenge.t_id;
  reply.hl = hl;
  reply.cvalid = cvalid;
  reply.dhvlen = static_cast<std::uint16_t>(host_public.size());
  reply.seqnum = reply_seqnum;
  reply.r = response;
  reply.dhv_h = host_public;
  reply.c2 = c2;
  return build_reply(reply);
}

// Drives a controller through Negotiate with the strict policy and returns
// the parsed Challenge.  The session is owned by the caller.
ChallengeMessage open_challenge(ControllerAuthSession& controller,
                              std::uint16_t negotiate_tid = kTid,
                              const std::vector<DhGroupId>& dh_offers = {
                                  DhGroupId::Null, DhGroupId::Ffdhe2048}) {
  Bytes negotiate = build_negotiate(negotiate_tid, 0, {HashId::Sha256},
                                   dh_offers);
  auto challenge_wire = controller.on_negotiate(negotiate);
  CHECK(challenge_wire.ok());
  return parse_challenge(challenge_wire.value()).value();
}

} // namespace

TEST_CASE("complete bidirectional mutual authentication succeeds") {
  SoftwareCryptoProvider crypto;
  ControllerAuthSession controller(crypto, strict_controller_config(100));
  HostAuthSession host(crypto, mutual_host_config(101));

  Bytes negotiate = host.build_negotiate();
  auto challenge_wire = controller.on_negotiate(negotiate);
  CHECK(challenge_wire.ok());
  ChallengeMessage challenge = parse_challenge(challenge_wire.value()).value();
  CHECK_EQ(challenge.hash_id, HashId::Sha256);
  CHECK_EQ(challenge.dh_group_id, DhGroupId::Ffdhe2048); // strongest allowed
  CHECK_EQ(challenge.seqnum, 100u);
  CHECK_EQ(challenge.dhv_c.size(), 256u);

  auto reply_wire = host.on_challenge(challenge_wire.value(), kHostKey);
  CHECK(reply_wire.ok());
  ReplyMessage reply = parse_reply(reply_wire.value()).value();
  CHECK_EQ(reply.cvalid, 1);
  CHECK_EQ(reply.c2.size(), 32u);
  CHECK_NE(reply.c2, challenge.c1); // fresh C2, no reflection
  CHECK_EQ(reply.dhv_h.size(), 256u);

  auto success1_wire =
      controller.on_reply(reply_wire.value(), kHostKey, kCtrlKey);
  CHECK(success1_wire.ok());
  Success1Message success1 = parse_success1(success1_wire.value()).value();
  CHECK_EQ(success1.rvalid, 1);
  CHECK_EQ(success1.r2.size(), 32u);

  // The host independently verifies R2 before emitting Success2.
  auto success2_wire = host.on_success1(success1_wire.value(), kCtrlKey);
  CHECK(success2_wire.ok());
  CHECK_EQ(host.state(), SessionState::Authenticated);

  Status done = controller.on_success2(success2_wire.value());
  CHECK(done.ok());
  CHECK_EQ(controller.state(), SessionState::Authenticated);
}

TEST_CASE("NULL DH downgrade to NULL-only offer is blocked by policy") {
  SoftwareCryptoProvider crypto;
  ControllerConfig config;
  config.nqns = kNqns;
  config.policy = Policy{}; // secure defaults: NULL forbidden
  ControllerAuthSession controller(crypto, config);

  Bytes downgrade =
      build_negotiate(kTid, 0, {HashId::Sha256}, {DhGroupId::Null});
  auto result = controller.on_negotiate(downgrade);
  CHECK_FALSE(result.ok());
  CHECK_EQ(result.error(), Error::NullDhForbidden);
  CHECK_EQ(controller.state(), SessionState::Failed);

  // A downgrade to a weak/unknown hash list is rejected at decode time.
  Bytes bad_hash =
      build_negotiate(kTid, 0, {static_cast<HashId>(0x09)},
                      {DhGroupId::Ffdhe2048});
  auto decoded = parse_negotiate(bad_hash);
  CHECK_FALSE(decoded.ok());
  CHECK_EQ(decoded.error(), Error::UnknownHashId);
}

TEST_CASE("NULL DH completes when policy explicitly permits it") {
  SoftwareCryptoProvider crypto;
  Policy policy;
  policy.allow_null_dh = true;
  policy.require_mutual = true;
  ControllerConfig cc;
  cc.nqns = kNqns;
  cc.policy = policy;
  cc.seqnum_source = []() { return 7u; };
  ControllerAuthSession controller(crypto, cc);

  HostConfig hc;
  hc.nqns = kNqns;
  hc.offered_hashes = {HashId::Sha256};
  hc.offered_dh_groups = {DhGroupId::Null};
  hc.mutual = true;
  hc.tid_source = []() { return 0x9999; };
  hc.seq_source = []() { return 8u; };
  HostAuthSession host(crypto, hc);

  Bytes negotiate = host.build_negotiate();
  auto ch = controller.on_negotiate(negotiate);
  CHECK(ch.ok());
  CHECK_EQ(parse_challenge(ch.value()).value().dh_group_id, DhGroupId::Null);
  auto rp = host.on_challenge(ch.value(), kHostKey);
  CHECK(rp.ok());
  auto s1 = controller.on_reply(rp.value(), kHostKey, kCtrlKey);
  CHECK(s1.ok());
  CHECK_EQ(parse_success1(s1.value()).value().rvalid, 1);
  auto s2 = host.on_success1(s1.value(), kCtrlKey);
  CHECK(s2.ok());
  CHECK(controller.on_success2(s2.value()).ok());
}

TEST_CASE("reflection attack reusing C1 as C2 is rejected") {
  SoftwareCryptoProvider crypto;
  ControllerAuthSession controller(crypto, strict_controller_config(100));
  ChallengeMessage challenge = open_challenge(controller);

  Bytes reflected_c2 = challenge.c1; // attacker reflects the controller nonce
  Bytes reply = craft_reply(crypto, challenge, kNqns, 0, 101, kHostKey,
                            &reflected_c2, 1);
  auto result = controller.on_reply(reply, kHostKey, kCtrlKey);
  CHECK_FALSE(result.ok());
  CHECK_EQ(result.error(), Error::ReflectionChallenge);
  CHECK_EQ(controller.state(), SessionState::Failed);
}

TEST_CASE("NQN mismatch invalidates the host response") {
  SoftwareCryptoProvider crypto;
  ControllerAuthSession controller(crypto, strict_controller_config(100));
  ChallengeMessage challenge = open_challenge(controller);

  NqnPair wrong_controller_nqn{kNqns.host,
                                "nqn.2026-12.example:impersonated"};
  Bytes reply = craft_reply(crypto, challenge, wrong_controller_nqn, 0, 101,
                            kHostKey, nullptr, 1);
  auto result = controller.on_reply(reply, kHostKey, kCtrlKey);
  CHECK_FALSE(result.ok());
  CHECK_EQ(result.error(), Error::ResponseMismatch);

  NqnPair wrong_host_nqn{"nqn.2014-08.org.nvmexpress:uuid:attacker",
                         kNqns.controller};
  ControllerAuthSession controller2(crypto, strict_controller_config(100));
  ChallengeMessage challenge2 = open_challenge(controller2);
  Bytes reply2 = craft_reply(crypto, challenge2, wrong_host_nqn, 0, 101,
                             kHostKey, nullptr, 1);
  auto result2 = controller2.on_reply(reply2, kHostKey, kCtrlKey);
  CHECK_EQ(result2.error(), Error::ResponseMismatch);
}

TEST_CASE("SC_C domain binding failure rejects tampered security context") {
  SoftwareCryptoProvider crypto;
  ControllerAuthSession controller(crypto, strict_controller_config(100));
  ChallengeMessage challenge = open_challenge(controller);

  // Controller negotiated sc_c == 0x00; the R transcript uses a tampered
  // sc_c == 0x01 (secure-channel concatenation context confusion).
  Bytes reply = craft_reply(crypto, challenge, kNqns, /*sc_c=*/0x01, 101,
                            kHostKey, nullptr, 1);
  auto result = controller.on_reply(reply, kHostKey, kCtrlKey);
  CHECK_FALSE(result.ok());
  CHECK_EQ(result.error(), Error::ResponseMismatch);
}

TEST_CASE("missing cvalid skips controller authentication and is blocked") {
  SoftwareCryptoProvider crypto;

  // Strict mandatory-mutual policy: cvalid=0 is an attack/skip attempt.
  ControllerAuthSession strict(crypto, strict_controller_config(100));
  ChallengeMessage challenge = open_challenge(strict);
  Bytes reply = craft_reply(crypto, challenge, kNqns, 0, 101, kHostKey, nullptr,
                            /*cvalid=*/0);
  auto rejected = strict.on_reply(reply, kHostKey, kCtrlKey);
  CHECK_FALSE(rejected.ok());
  CHECK_EQ(rejected.error(), Error::CvalidMissing);

  // A policy that explicitly allows unidirectional auth accepts cvalid=0
  // and emits Success1 with rvalid=0 (no controller R2).
  ControllerConfig uni_config = strict_controller_config(100);
  uni_config.policy.require_mutual = false;
  ControllerAuthSession uni(crypto, uni_config);
  ChallengeMessage uni_challenge = open_challenge(uni);
  Bytes uni_reply = craft_reply(crypto, uni_challenge, kNqns, 0, 101,
                                kHostKey, nullptr, 0);
  auto success1 = uni.on_reply(uni_reply, kHostKey, Bytes{});
  CHECK(success1.ok());
  Success1Message s1 = parse_success1(success1.value()).value();
  CHECK_EQ(s1.rvalid, 0);
  CHECK_TRUE(s1.r2.empty());
  Status done = uni.on_success2(build_success2(kTid));
  CHECK(done.ok());
  CHECK_EQ(uni.state(), SessionState::Authenticated);
}

TEST_CASE("t_id tampering and cross-transaction binding are rejected") {
  SoftwareCryptoProvider crypto;
  ControllerAuthSession controller(crypto, strict_controller_config(100));
  ChallengeMessage challenge =
      open_challenge(controller, /*negotiate_tid=*/0x1111);
  Bytes reply = craft_reply(crypto, challenge, kNqns, 0, 101, kHostKey);
  CHECK_EQ(reply[4], 0x11);
  CHECK_EQ(reply[5], 0x11);
  reply[4] = 0x22; // tamper t_id to 0x2222
  reply[5] = 0x22;
  auto result = controller.on_reply(reply, kHostKey, kCtrlKey);
  CHECK_FALSE(result.ok());
  CHECK_EQ(result.error(), Error::TidMismatch);
}

TEST_CASE("seqnum replay with equal or stale sequence is blocked") {
  SoftwareCryptoProvider crypto;

  ControllerAuthSession equal_session(crypto, strict_controller_config(100));
  ChallengeMessage equal_challenge = open_challenge(equal_session); // s1=100
  Bytes equal_reply = craft_reply(crypto, equal_challenge, kNqns, 0,
                                 /*s2=*/100, kHostKey);
  auto equal_result =
      equal_session.on_reply(equal_reply, kHostKey, kCtrlKey);
  CHECK_EQ(equal_result.error(), Error::SeqnumReplay);

  ControllerAuthSession stale_session(crypto, strict_controller_config(100));
  ChallengeMessage stale_challenge = open_challenge(stale_session);
  Bytes stale_reply = craft_reply(crypto, stale_challenge, kNqns, 0,
                                 /*s2=*/99, kHostKey);
  auto stale_result = stale_session.on_reply(stale_reply, kHostKey, kCtrlKey);
  CHECK_EQ(stale_result.error(), Error::SeqnumReplay);
}

TEST_CASE("duplicate and out-of-order messages are rejected by state machine") {
  SoftwareCryptoProvider crypto;

  // Clean exchange completes; a second Success2 after Authenticated is OOO.
  {
    ControllerAuthSession controller(crypto, strict_controller_config(100));
    HostAuthSession host(crypto, mutual_host_config(101));
    Bytes negotiate = host.build_negotiate();
    Bytes challenge = controller.on_negotiate(negotiate).value();
    Bytes reply = host.on_challenge(challenge, kHostKey).value();
    Bytes success1 = controller.on_reply(reply, kHostKey, kCtrlKey).value();
    auto success2_r = host.on_success1(success1, kCtrlKey);
    CHECK(success2_r.ok());
    CHECK(controller.on_success2(success2_r.value()).ok());
    CHECK_EQ(controller.state(), SessionState::Authenticated);
    auto late = controller.on_success2(success2_r.value());
    CHECK_FALSE(late.ok());
    CHECK_EQ(late.error(), Error::StateOutOfOrder);
  }

  // Replaying the same Reply after Success1 is emitted is blocked and the
  // transaction is terminalized; replaying Negotiate is also rejected.
  {
    ControllerAuthSession controller(crypto, strict_controller_config(100));
    HostAuthSession host(crypto, mutual_host_config(101));
    Bytes negotiate = host.build_negotiate();
    Bytes challenge = controller.on_negotiate(negotiate).value();
    Bytes reply = host.on_challenge(challenge, kHostKey).value();
    Bytes success1 = controller.on_reply(reply, kHostKey, kCtrlKey).value();
    CHECK_EQ(controller.state(), SessionState::ReplyAccepted);
    auto duplicate = controller.on_reply(reply, kHostKey, kCtrlKey);
    CHECK_FALSE(duplicate.ok());
    CHECK_EQ(duplicate.error(), Error::StateOutOfOrder);
    CHECK_EQ(controller.state(), SessionState::Failed);
    auto renegotiate = controller.on_negotiate(negotiate);
    CHECK_FALSE(renegotiate.ok());
    CHECK_EQ(renegotiate.error(), Error::StateOutOfOrder);
  }

  // Success2 before any Success1 is out of order.
  {
    ControllerAuthSession controller(crypto, strict_controller_config(100));
    auto early = controller.on_success2(build_success2(kTid));
    CHECK_FALSE(early.ok());
    CHECK_EQ(early.error(), Error::StateOutOfOrder);
  }
}

TEST_CASE("host verifies R2 and rejects tampered or missing rvalid") {
  SoftwareCryptoProvider crypto;
  ControllerAuthSession controller(crypto, strict_controller_config(100));
  HostConfig host_config = mutual_host_config(101);
  HostAuthSession host(crypto, host_config);

  Bytes negotiate = host.build_negotiate();
  auto challenge_r = controller.on_negotiate(negotiate);
  CHECK(challenge_r.ok());
  Bytes challenge = challenge_r.value();
  auto reply_r = host.on_challenge(challenge, kHostKey);
  CHECK(reply_r.ok());
  Bytes reply = reply_r.value();
  auto success1_r = controller.on_reply(reply, kHostKey, kCtrlKey);
  CHECK(success1_r.ok());
  Bytes success1 = success1_r.value();

  // Flip the first R2 byte (R2 starts at offset 16 for hl=32/rvalid=1).
  Bytes tampered = success1;
  tampered[16] ^= 0x01;
  auto bad_r2 = host.on_success1(tampered, kCtrlKey);
  CHECK_FALSE(bad_r2.ok());
  CHECK_EQ(bad_r2.error(), Error::ResponseMismatch);
  CHECK_EQ(host.state(), SessionState::Failed);

  // A fresh host that reaches ReplyAccepted rejects rvalid=0 in mutual mode.
  ControllerAuthSession controller2(crypto, strict_controller_config(100));
  HostAuthSession host2(crypto, mutual_host_config(101));
  Bytes negotiate2 = host2.build_negotiate();
  auto challenge2_r = controller2.on_negotiate(negotiate2);
  CHECK(challenge2_r.ok());
  CHECK(host2.on_challenge(challenge2_r.value(), kHostKey).ok());
  Success1Message no_rvalid;
  no_rvalid.t_id = kTid;
  no_rvalid.hl = 32;
  no_rvalid.rvalid = 0;
  auto missing = host2.on_success1(build_success1(no_rvalid), kCtrlKey);
  CHECK_FALSE(missing.ok());
  CHECK_EQ(missing.error(), Error::RvalidMissing);
}

TEST_CASE("failure messages move sessions to terminal failed state") {
  SoftwareCryptoProvider crypto;
  ControllerAuthSession controller(crypto, strict_controller_config());
  Bytes failure1 =
      build_failure(MsgType::Failure1, kTid, FailureReason::IncorrectPayload);
  Status status = controller.on_failure(failure1);
  CHECK(status.ok());
  CHECK_EQ(controller.state(), SessionState::Failed);

  HostAuthSession host(crypto, mutual_host_config());
  Bytes failure2 =
      build_failure(MsgType::Failure2, kTid, FailureReason::AuthFailed, 0x01);
  CHECK(host.on_failure(failure2).ok());
  CHECK_EQ(host.state(), SessionState::Failed);
}

TEST_CASE("callback crypto provider drives a NULL-DH mutual flow") {
  SoftwareCryptoProvider software;
  CryptoCallbacks callbacks;
  callbacks.hash = [&](HashId alg, const Bytes& message) {
    return software.hash(alg, message.data(), message.size());
  };
  callbacks.hmac = [&](HashId alg, const Bytes& key, const Bytes& message) {
    return software.hmac(alg, key.data(), key.size(), message.data(),
                         message.size());
  };
  callbacks.dh_generate = [&](DhGroupId group, Bytes& public_out) {
    return software.dh_generate(group, public_out);
  };
  callbacks.dh_shared = [&](DhGroupId group, const Bytes& priv,
                            const Bytes& peer) {
    return software.dh_shared(group, priv, peer);
  };
  callbacks.random = [&](std::size_t length) {
    return software.random_bytes(length);
  };
  CallbackCryptoProvider crypto(std::move(callbacks));

  Policy policy;
  policy.allow_null_dh = true;
  ControllerConfig cc;
  cc.nqns = kNqns;
  cc.policy = policy;
  cc.seqnum_source = []() { return 7u; };
  ControllerAuthSession controller(crypto, cc);

  HostConfig hc;
  hc.nqns = kNqns;
  hc.offered_hashes = {HashId::Sha256};
  hc.offered_dh_groups = {DhGroupId::Null};
  hc.mutual = true;
  hc.tid_source = []() { return 0x9999; };
  hc.seq_source = []() { return 8u; };
  HostAuthSession host(crypto, hc);

  Bytes negotiate = host.build_negotiate();
  auto challenge = controller.on_negotiate(negotiate);
  CHECK(challenge.ok());
  auto reply = host.on_challenge(challenge.value(), kHostKey);
  CHECK(reply.ok());
  auto success1 = controller.on_reply(reply.value(), kHostKey, kCtrlKey);
  CHECK(success1.ok());
  auto success2 = host.on_success1(success1.value(), kCtrlKey);
  CHECK(success2.ok());
  CHECK(controller.on_success2(success2.value()).ok());
}
