#include "eap_potp/eap_potp.hpp"

#include <iostream>
#include <string>
#include <vector>

using namespace eap_potp;

namespace {

int g_check_failures = 0;

#define CHECK(condition)                                                                          \
  do {                                                                                            \
    if (!(condition)) {                                                                          \
      std::cerr << "CHECK failed: " #condition " at " << __FILE__ << ":" << __LINE__ << '\n';    \
      ++g_check_failures;                                                                        \
    }                                                                                             \
  } while (0)

#define CHECK_EQ(actual, expected)                                                                \
  do {                                                                                            \
    const auto check_actual = (actual);                                                           \
    const auto check_expected = (expected);                                                       \
    if (!(check_actual == check_expected)) {                                                      \
      std::cerr << "CHECK_EQ failed: " #actual " != " #expected " at " << __FILE__               \
                 << ":" << __LINE__ << '\n';                                                      \
      ++g_check_failures;                                                                        \
    }                                                                                             \
  } while (0)

Bytes hexToBytes(const std::string& hex) {
  Bytes result;
  result.reserve(hex.size() / 2);
  for (std::size_t i = 0; i < hex.size(); i += 2) {
    const auto nibble = [](char value) -> int {
      if (value >= '0' && value <= '9') return value - '0';
      if (value >= 'a' && value <= 'f') return value - 'a' + 10;
      if (value >= 'A' && value <= 'F') return value - 'A' + 10;
      return -1;
    };
    const int high = nibble(hex[i]);
    const int low = nibble(hex[i + 1]);
    result.push_back(static_cast<std::uint8_t>((high << 4) | low));
  }
  return result;
}

Bytes deterministicRandom(std::size_t length) {
  static std::uint64_t counter = 0;
  Bytes output;
  while (output.size() < length) {
    const Bytes block = hmacSha256(bytesFromText("eap-potp-test-rng/v1"),
                                   encodeBe64(++counter));
    output.insert(output.end(), block.begin(), block.end());
  }
  output.resize(length);
  return output;
}

GatewayConfig makeConfig(std::uint32_t window = 4,
                         std::uint32_t lock_threshold = 5) {
  GatewayConfig config;
  config.otp_digits = 8;
  config.prf_iterations = 1;
  config.minimum_iterations = 1;
  config.maximum_iterations = 10000;
  config.lookahead_window = window;
  config.lock_threshold = lock_threshold;
  config.nonce_length = 32;
  config.session_id_length = 16;
  return config;
}

Bytes seedFor(const std::string& label) {
  return sha256Digest(bytesFromText(label));
}

const Attribute* findAttribute(const Frame& frame, AttributeType type) {
  for (const Attribute& attribute : frame.attributes) {
    if (attribute.type == type) {
      return &attribute;
    }
  }
  return nullptr;
}

void checkCodecRoundTrip(const Frame& frame) {
  const Bytes wire = encodeFrame(frame);
  const Frame decoded = decodeFrame(wire);
  CHECK_EQ(static_cast<int>(decoded.state), static_cast<int>(frame.state));
  CHECK_EQ(decoded.flags.bits(), frame.flags.bits());
  CHECK_EQ(decoded.attributes.size(), frame.attributes.size());
  for (std::size_t i = 0; i < frame.attributes.size(); ++i) {
    CHECK_EQ(static_cast<int>(decoded.attributes[i].type),
             static_cast<int>(frame.attributes[i].type));
    CHECK(decoded.attributes[i].value == frame.attributes[i].value);
  }
}

struct FlowArtifacts {
  Frame initial_challenge;
  Frame first_response;
  Frame server_proof;
  Frame client_proof;
  Frame success;
  ClientOutcome first_client_outcome;
  ClientOutcome client_proof_outcome;
  ClientOutcome final_client_outcome;
  ServerOutcome server_proof_outcome;
  ServerOutcome final_server_outcome;
};

FlowArtifacts runNormalHandshake(TokenStore& store,
                                const std::string& user,
                                const std::string& nas,
                                std::uint64_t last_counter,
                                std::uint64_t peer_counter,
                                const GatewayConfig& config,
                                const Bytes& seed,
                                const std::string& outer_nas,
                                bool check_retransmission = false) {
  FlowArtifacts flow;
  store.provision(user, seed, last_counter, config);

  GatewayServer server(store, config, deterministicRandom);
  TokenPeer peer(TokenCredential{user, seed, peer_counter, config.otp_digits},
                 nas, config, deterministicRandom);

  flow.initial_challenge = server.start(user);
  flow.first_client_outcome = peer.handle(flow.initial_challenge);
  CHECK(flow.first_client_outcome.reply.has_value());
  if (!flow.first_client_outcome.reply.has_value()) {
    return flow;
  }
  flow.first_response = *flow.first_client_outcome.reply;

  flow.server_proof_outcome = server.handle(flow.first_response, nas);
  flow.server_proof = flow.server_proof_outcome.frame;
  CHECK_EQ(flow.server_proof_outcome.error, ErrorCode::None);

  if (check_retransmission) {
    const ServerOutcome duplicate = server.handle(flow.first_response, nas);
    CHECK(encodeFrame(duplicate.frame) == encodeFrame(flow.server_proof));
  }

  flow.client_proof_outcome = peer.handle(flow.server_proof);
  CHECK(flow.client_proof_outcome.reply.has_value());
  CHECK(flow.client_proof_outcome.server_authenticated);
  if (flow.client_proof_outcome.reply.has_value()) {
    flow.client_proof = *flow.client_proof_outcome.reply;
  }

  flow.final_server_outcome = server.handle(flow.client_proof, outer_nas);
  flow.success = flow.final_server_outcome.frame;

  if (check_retransmission && flow.final_server_outcome.authenticated) {
    const ServerOutcome duplicate =
        server.handle(flow.client_proof, outer_nas);
    CHECK(duplicate.authenticated);
    CHECK(encodeFrame(duplicate.frame) == encodeFrame(flow.success));
  }

  flow.final_client_outcome = peer.handle(flow.success);
  return flow;
}

void testCryptoVectors() {
  const Bytes empty_digest = sha256Digest(Bytes{});
  CHECK(empty_digest == hexToBytes(
                           "e3b0c44298fc1c149afbf4c8996fb924"
                           "27ae41e4649b934ca495991b7852b855"));
  CHECK(sha256Digest(bytesFromText("abc")) ==
        hexToBytes("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  const Bytes hmac = hmacSha256(
      bytesFromText("key"),
      bytesFromText("The quick brown fox jumps over the lazy dog"));
  CHECK(hmac == hexToBytes(
                    "f7bc83f430538424b13298e6aa6fb143ef4d59"
                    "a14946175997479dbc2d1a3cd8"));

  const Bytes seed = seedFor("crypto-vector");
  const std::string otp = generateHotpOtp(seed, 7, 8);
  CHECK_EQ(otp.size(), 8U);
  CHECK(verifyHotpOtp(seed, 7, otp, 8));
  std::string wrong = otp;
  wrong[0] = wrong[0] == '0' ? '1' : '0';
  CHECK(!verifyHotpOtp(seed, 7, wrong, 8));
}

void testNormalMutualAuthentication() {
  TokenStore store;
  const GatewayConfig config = makeConfig(4, 5);
  const Bytes seed = seedFor("alice-token-seed");
  const std::string user = "alice";
  const std::string nas = "nas-primary-01";

  const FlowArtifacts flow = runNormalHandshake(
      store, user, nas, 10, 12, config, seed, nas, true);

  CHECK_EQ(flow.server_proof_outcome.error, ErrorCode::None);
  CHECK(flow.server_proof_outcome.frame.state == FrameState::Challenge);
  CHECK_EQ(flow.final_server_outcome.error, ErrorCode::None);
  CHECK(flow.final_server_outcome.authenticated);
  CHECK(flow.final_server_outcome.frame.state == FrameState::Success);
  CHECK(flow.final_client_outcome.authenticated);
  CHECK(flow.final_client_outcome.server_authenticated);
  CHECK_EQ(flow.final_client_outcome.error, ErrorCode::None);

  const TokenRecord* record = store.find(user);
  CHECK(record != nullptr);
  CHECK_EQ(record->last_counter, 12U);
  CHECK_EQ(record->failure_count, 0U);
  CHECK(!record->locked);

  CHECK_EQ(flow.final_server_outcome.keys.msk.size(), kMskSize);
  CHECK_EQ(flow.final_server_outcome.keys.emsk.size(), kEmskSize);
  CHECK(flow.final_server_outcome.keys.msk ==
        flow.final_client_outcome.keys.msk);
  CHECK(flow.final_server_outcome.keys.emsk ==
        flow.final_client_outcome.keys.emsk);
  CHECK(flow.final_server_outcome.keys.session_id ==
        flow.final_client_outcome.keys.session_id);
  CHECK_EQ(flow.final_client_outcome.keys.consumed_counter, 12U);

  CHECK(flow.server_proof_outcome.keys.msk.empty());
  CHECK(flow.client_proof_outcome.keys.msk.empty());
  CHECK(flow.server_proof_outcome.keys.emsk.empty());

  CHECK_EQ(findAttribute(flow.initial_challenge, AttributeType::SNonce)->value.size(),
           config.nonce_length);
  CHECK_EQ(findAttribute(flow.initial_challenge, AttributeType::SessionId)->value.size(),
           config.session_id_length);
  CHECK(readBe32(findAttribute(flow.initial_challenge,
                               AttributeType::IterationCount)->value) == 1U);
  CHECK(findAttribute(flow.initial_challenge, AttributeType::Mac) == nullptr);

  const Attribute* otp_attribute =
      findAttribute(flow.first_response, AttributeType::Otp);
  CHECK(otp_attribute != nullptr);
  CHECK(textFromBytes(otp_attribute->value) ==
        generateHotpOtp(seed, 12, 8));
  CHECK_EQ(readBe64(findAttribute(flow.first_response,
                                  AttributeType::Counter)->value),
           12U);
  CHECK_EQ(findAttribute(flow.first_response, AttributeType::PNonce)->value.size(),
           config.nonce_length);

  CHECK_EQ(findAttribute(flow.server_proof, AttributeType::Mac)->value.size(),
           kMacSize);
  CHECK_EQ(findAttribute(flow.client_proof, AttributeType::Mac)->value.size(),
           kMacSize);
  const ChannelBinding binding = ChannelBinding::decode(
      findAttribute(flow.client_proof, AttributeType::ChannelBinding)->value);
  CHECK_EQ(binding.nas_identifier, nas);
  CHECK_EQ(findAttribute(flow.success, AttributeType::Mac)->value.size(),
           kMacSize);

  checkCodecRoundTrip(flow.initial_challenge);
  checkCodecRoundTrip(flow.first_response);
  checkCodecRoundTrip(flow.server_proof);
  checkCodecRoundTrip(flow.client_proof);
  checkCodecRoundTrip(flow.success);

  const Bytes snapshot = store.serialize();
  TokenStore restored = TokenStore::deserialize(snapshot);
  const TokenRecord* restored_record = restored.find(user);
  CHECK(restored_record != nullptr);
  CHECK_EQ(restored_record->last_counter, 12U);
  CHECK_EQ(restored_record->failure_count, 0U);
  CHECK(!restored_record->locked);
  CHECK(restored_record->seed == seed);

  GatewayServer restored_server(restored, config, deterministicRandom);
  TokenPeer restored_peer(TokenCredential{user, seed, 12, 8}, nas, config,
                          deterministicRandom);
  const Frame restored_initial = restored_server.start(user);
  const ClientOutcome restored_first = restored_peer.handle(restored_initial);
  CHECK(restored_first.reply.has_value());
  const ServerOutcome restored_replay =
      restored_server.handle(*restored_first.reply, nas);
  CHECK_EQ(restored_replay.error, ErrorCode::CounterReplayed);
}

void testWindowForwardAndReplayRejection() {
  TokenStore store;
  const GatewayConfig config = makeConfig(5, 5);
  const Bytes seed = seedFor("bob-window-seed");
  const std::string user = "bob";
  const std::string nas = "nas-window";
  store.provision(user, seed, 10, config);

  GatewayServer server(store, config, deterministicRandom);
  TokenPeer forward_peer(TokenCredential{user, seed, 15, 8}, nas, config,
                         deterministicRandom);
  const Frame initial = server.start(user);
  const ClientOutcome first = forward_peer.handle(initial);
  CHECK(first.reply.has_value());
  const ServerOutcome proof = server.handle(*first.reply, nas);
  CHECK_EQ(proof.error, ErrorCode::None);
  const ClientOutcome final_proof = forward_peer.handle(proof.frame);
  CHECK(final_proof.reply.has_value());
  const ServerOutcome success =
      server.handle(*final_proof.reply, nas);
  CHECK(success.authenticated);
  CHECK_EQ(store.find(user)->last_counter, 15U);

  GatewayServer replay_server(store, config, deterministicRandom);
  TokenPeer replay_peer(TokenCredential{user, seed, 15, 8}, nas, config,
                        deterministicRandom);
  const Frame replay_initial = replay_server.start(user);
  const ClientOutcome replay_first = replay_peer.handle(replay_initial);
  CHECK(replay_first.reply.has_value());
  const ServerOutcome replay_result =
      replay_server.handle(*replay_first.reply, nas);
  CHECK(replay_result.frame.state == FrameState::Failure);
  CHECK_EQ(replay_result.error, ErrorCode::CounterReplayed);
  CHECK_EQ(store.find(user)->last_counter, 15U);
  CHECK_EQ(store.find(user)->failure_count, 1U);

  GatewayServer lower_server(store, config, deterministicRandom);
  TokenPeer lower_peer(TokenCredential{user, seed, 14, 8}, nas, config,
                       deterministicRandom);
  const Frame lower_initial = lower_server.start(user);
  const ClientOutcome lower_first = lower_peer.handle(lower_initial);
  CHECK(lower_first.reply.has_value());
  const ServerOutcome lower_result =
      lower_server.handle(*lower_first.reply, nas);
  CHECK_EQ(lower_result.error, ErrorCode::CounterReplayed);
  CHECK_EQ(store.find(user)->failure_count, 2U);
  CHECK_EQ(store.find(user)->last_counter, 15U);
}

void testOverlappingSessionsCannotConsumeCounterTwice() {
  TokenStore store;
  const GatewayConfig config = makeConfig(5, 5);
  const Bytes seed = seedFor("overlap-seed");
  const std::string user = "overlap";
  const std::string nas = "nas-overlap";
  store.provision(user, seed, 10, config);

  GatewayServer server(store, config, deterministicRandom);
  TokenPeer peer_a(TokenCredential{user, seed, 12, 8}, nas, config,
                   deterministicRandom);
  TokenPeer peer_b(TokenCredential{user, seed, 12, 8}, nas, config,
                   deterministicRandom);

  const Frame initial_a = server.start(user);
  const ClientOutcome first_a = peer_a.handle(initial_a);
  const ServerOutcome proof_a = server.handle(*first_a.reply, nas);
  const ClientOutcome proof_a_client = peer_a.handle(proof_a.frame);
  CHECK(proof_a_client.reply.has_value());
  const Frame final_a = *proof_a_client.reply;

  const Frame initial_b = server.start(user);
  const ClientOutcome first_b = peer_b.handle(initial_b);
  const ServerOutcome proof_b = server.handle(*first_b.reply, nas);
  const ClientOutcome proof_b_client = peer_b.handle(proof_b.frame);
  CHECK(proof_b_client.reply.has_value());
  const Frame final_b = *proof_b_client.reply;

  const ServerOutcome success_a = server.handle(final_a, nas);
  CHECK(success_a.authenticated);
  CHECK_EQ(store.find(user)->last_counter, 12U);

  const ServerOutcome duplicate_counter_b = server.handle(final_b, nas);
  CHECK(duplicate_counter_b.frame.state == FrameState::Failure);
  CHECK_EQ(duplicate_counter_b.error, ErrorCode::CounterReplayed);
  CHECK_EQ(store.find(user)->last_counter, 12U);
  CHECK_EQ(store.find(user)->failure_count, 1U);

  const ClientOutcome client_a_done = peer_a.handle(success_a.frame);
  CHECK(client_a_done.authenticated);
  CHECK_EQ(client_a_done.keys.consumed_counter, 12U);
}

void testResynchronizationWithTwoAdjacentOtps() {
  TokenStore store;
  const GatewayConfig config = makeConfig(3, 5);
  const Bytes seed = seedFor("carol-resync-seed");
  const std::string user = "carol";
  const std::string nas = "nas-resync";
  store.provision(user, seed, 10, config);

  GatewayServer server(store, config, deterministicRandom);
  TokenPeer peer(TokenCredential{user, seed, 20, 8}, nas, config,
                 deterministicRandom);

  const Frame initial = server.start(user);
  const ClientOutcome first_outcome = peer.handle(initial);
  CHECK(first_outcome.reply.has_value());

  const ServerOutcome resync_request = server.handle(*first_outcome.reply, nas);
  CHECK(resync_request.resync_requested);
  CHECK_EQ(resync_request.error, ErrorCode::None);
  CHECK(resync_request.frame.flags.resync);
  CHECK(resync_request.frame.state == FrameState::Challenge);
  CHECK(findAttribute(resync_request.frame, AttributeType::Mac) == nullptr);

  const ClientOutcome pair_outcome = peer.handle(resync_request.frame);
  CHECK(pair_outcome.reply.has_value());
  const Frame pair_response = *pair_outcome.reply;
  CHECK_EQ(readBe64(findAttribute(pair_response, AttributeType::Counter)->value),
           20U);
  CHECK(textFromBytes(findAttribute(pair_response, AttributeType::Otp)->value) ==
        generateHotpOtp(seed, 20, 8));
  const Attribute* next_otp =
      findAttribute(pair_response, AttributeType::NextOtp);
  CHECK(next_otp != nullptr);
  CHECK(textFromBytes(next_otp->value) == generateHotpOtp(seed, 21, 8));

  const ServerOutcome proof = server.handle(pair_response, nas);
  CHECK_EQ(proof.error, ErrorCode::None);
  CHECK(proof.frame.flags.resync);
  CHECK_EQ(findAttribute(proof.frame, AttributeType::Mac)->value.size(),
           2 * kMacSize);

  const ClientOutcome client_proof = peer.handle(proof.frame);
  CHECK(client_proof.server_authenticated);
  CHECK(client_proof.reply.has_value());
  CHECK_EQ(findAttribute(*client_proof.reply, AttributeType::Mac)->value.size(),
           2 * kMacSize);

  const ServerOutcome success = server.handle(*client_proof.reply, nas);
  CHECK(success.authenticated);
  CHECK_EQ(success.error, ErrorCode::None);
  CHECK_EQ(success.keys.consumed_counter, 21U);
  CHECK_EQ(store.find(user)->last_counter, 21U);
  CHECK_EQ(store.find(user)->failure_count, 0U);

  const ClientOutcome final_client = peer.handle(success.frame);
  CHECK(final_client.authenticated);
  CHECK_EQ(final_client.keys.consumed_counter, 21U);
  CHECK(success.keys.msk == final_client.keys.msk);
  CHECK(success.keys.emsk == final_client.keys.emsk);

  checkCodecRoundTrip(pair_response);
  checkCodecRoundTrip(proof.frame);
  checkCodecRoundTrip(success.frame);
}

void testResyncBruteForceLocking() {
  TokenStore store;
  const GatewayConfig config = makeConfig(3, 3);
  const Bytes seed = seedFor("resync-lock-seed");
  const std::string user = "resync-lock";
  const std::string nas = "nas-lock";
  store.provision(user, seed, 10, config);

  for (std::uint32_t attempt = 1; attempt <= 3; ++attempt) {
    GatewayServer server(store, config, deterministicRandom);
    TokenPeer peer(TokenCredential{user, seed, 30, 8}, nas, config,
                   deterministicRandom);

    const Frame initial = server.start(user);
    const ClientOutcome first = peer.handle(initial);
    CHECK(first.reply.has_value());
    const ServerOutcome resync_request = server.handle(*first.reply, nas);
    CHECK(resync_request.resync_requested);

    const ClientOutcome pair = peer.handle(resync_request.frame);
    CHECK(pair.reply.has_value());
    Frame bad_pair = *pair.reply;
    Attribute* next_otp =
        const_cast<Attribute*>(findAttribute(bad_pair, AttributeType::NextOtp));
    CHECK(next_otp != nullptr);
    std::string wrong_next = generateHotpOtp(seed, 31, 8);
    wrong_next[0] = wrong_next[0] == '0' ? '1' : '0';
    next_otp->value = bytesFromText(wrong_next);

    const ServerOutcome failure = server.handle(bad_pair, nas);
    CHECK(failure.frame.state == FrameState::Failure);
    CHECK_EQ(failure.error, ErrorCode::ResyncPairInvalid);
    CHECK_EQ(store.find(user)->failure_count, attempt);
  }

  const TokenRecord* locked_record = store.find(user);
  CHECK(locked_record->locked);
  CHECK_EQ(locked_record->last_counter, 10U);

  GatewayServer locked_server(store, config, deterministicRandom);
  TokenPeer locked_peer(TokenCredential{user, seed, 30, 8}, nas, config,
                        deterministicRandom);
  const Frame initial = locked_server.start(user);
  const ClientOutcome first = locked_peer.handle(initial);
  CHECK(first.reply.has_value());
  const ServerOutcome rejected = locked_server.handle(*first.reply, nas);
  CHECK_EQ(rejected.error, ErrorCode::TokenLocked);
  CHECK(rejected.frame.state == FrameState::Failure);
  CHECK_EQ(store.find(user)->failure_count, 3U);
  CHECK_EQ(store.find(user)->last_counter, 10U);
}

void testChannelBindingMismatch() {
  TokenStore store;
  const GatewayConfig config = makeConfig(4, 5);
  const Bytes seed = seedFor("dave-binding-seed");
  const std::string user = "dave";
  const std::string approved_nas = "nas-approved";
  const std::string outer_nas = "nas-relay-attacker";

  const FlowArtifacts flow = runNormalHandshake(
      store, user, approved_nas, 10, 12, config, seed, outer_nas, false);

  CHECK(flow.final_server_outcome.frame.state == FrameState::Failure);
  CHECK_EQ(flow.final_server_outcome.error,
           ErrorCode::ChannelBindingMismatch);
  CHECK_EQ(flow.final_client_outcome.error,
           ErrorCode::ChannelBindingMismatch);
  CHECK(!flow.final_server_outcome.authenticated);
  CHECK(flow.final_server_outcome.keys.msk.empty());
  CHECK_EQ(store.find(user)->last_counter, 10U);
  CHECK_EQ(store.find(user)->failure_count, 1U);

  const Frame binding_frame = flow.client_proof;
  const ChannelBinding binding = ChannelBinding::decode(
      findAttribute(binding_frame, AttributeType::ChannelBinding)->value);
  CHECK_EQ(binding.nas_identifier, approved_nas);
}

void testStateAndAttributeBoundaryRejection() {
  TokenStore store;
  const GatewayConfig config = makeConfig(4, 5);
  const Bytes seed = seedFor("edge-seed");
  const std::string user = "edge";
  const std::string nas = "nas-edge";
  store.provision(user, seed, 0, config);

  GatewayServer server(store, config, deterministicRandom);
  const Frame initial = server.start(user);
  const Bytes session_id =
      findAttribute(initial, AttributeType::SessionId)->value;

  Frame missing_response;
  missing_response.state = FrameState::Response;
  missing_response.attributes.push_back(
      {AttributeType::Version, Bytes{kFrameVersion}});
  missing_response.attributes.push_back(
      {AttributeType::SessionId, session_id});
  const ServerOutcome missing = server.handle(missing_response, nas);
  CHECK(missing.frame.state == FrameState::Failure);
  CHECK_EQ(missing.error, ErrorCode::MissingAttribute);

  GatewayServer duplicate_server(store, config, deterministicRandom);
  TokenPeer peer(TokenCredential{user, seed, 1, 8}, nas, config,
                 deterministicRandom);
  const Frame duplicate_initial = duplicate_server.start(user);
  const ClientOutcome first = peer.handle(duplicate_initial);
  CHECK(first.reply.has_value());
  Frame duplicate_response = *first.reply;
  duplicate_response.attributes.push_back(
      {AttributeType::Otp, bytesFromText("00000000")});
  const ServerOutcome duplicate =
      duplicate_server.handle(duplicate_response, nas);
  CHECK_EQ(duplicate.error, ErrorCode::DuplicateAttribute);

  GatewayServer order_server(store, config, deterministicRandom);
  const Frame order_initial = order_server.start(user);
  const Bytes order_session =
      findAttribute(order_initial, AttributeType::SessionId)->value;
  Frame out_of_order;
  out_of_order.state = FrameState::Challenge;
  out_of_order.attributes.push_back(
      {AttributeType::Version, Bytes{kFrameVersion}});
  out_of_order.attributes.push_back(
      {AttributeType::SessionId, order_session});
  const ServerOutcome order_result = order_server.handle(out_of_order, nas);
  CHECK_EQ(order_result.error, ErrorCode::InvalidState);

  TokenPeer client_without_session(TokenCredential{user, seed, 1, 8}, nas,
                                   config, deterministicRandom);
  Frame premature_success;
  premature_success.state = FrameState::Success;
  premature_success.attributes.push_back(
      {AttributeType::SessionId, encodeBe64(1)});
  const ClientOutcome premature = client_without_session.handle(premature_success);
  CHECK_EQ(premature.error, ErrorCode::InvalidState);
  CHECK(!premature.reply.has_value());
}

void testMacTamperingRejected() {
  TokenStore store;
  const GatewayConfig config = makeConfig(4, 5);
  const Bytes seed = seedFor("mac-tamper-seed");
  const std::string user = "mac-tamper";
  const std::string nas = "nas-mac";
  store.provision(user, seed, 10, config);

  GatewayServer server(store, config, deterministicRandom);
  TokenPeer peer(TokenCredential{user, seed, 11, 8}, nas, config,
                 deterministicRandom);
  const Frame initial = server.start(user);
  const ClientOutcome first = peer.handle(initial);
  const ServerOutcome proof = server.handle(*first.reply, nas);
  CHECK_EQ(proof.error, ErrorCode::None);

  Frame tampered_server_proof = proof.frame;
  Attribute* server_mac = const_cast<Attribute*>(
      findAttribute(tampered_server_proof, AttributeType::Mac));
  CHECK(server_mac != nullptr);
  server_mac->value[0] ^= 0x01U;
  const ClientOutcome client_rejection = peer.handle(tampered_server_proof);
  CHECK_EQ(client_rejection.error, ErrorCode::ServerMacMismatch);
  CHECK(!client_rejection.reply.has_value());
  CHECK(!client_rejection.server_authenticated);

  TokenStore client_store;
  const Bytes client_seed = seedFor("client-mac-seed");
  client_store.provision(user, client_seed, 10, config);
  GatewayServer client_mac_server(client_store, config, deterministicRandom);
  TokenPeer client_mac_peer(TokenCredential{user, client_seed, 11, 8}, nas,
                            config, deterministicRandom);
  const Frame client_initial = client_mac_server.start(user);
  const ClientOutcome client_first = client_mac_peer.handle(client_initial);
  const ServerOutcome client_proof_challenge =
      client_mac_server.handle(*client_first.reply, nas);
  const ClientOutcome client_final_proof =
      client_mac_peer.handle(client_proof_challenge.frame);
  Frame tampered_client_proof = *client_final_proof.reply;
  Attribute* client_mac = const_cast<Attribute*>(
      findAttribute(tampered_client_proof, AttributeType::Mac));
  client_mac->value[31] ^= 0x80U;
  const ServerOutcome server_rejection =
      client_mac_server.handle(tampered_client_proof, nas);
  CHECK_EQ(server_rejection.error, ErrorCode::MacMismatch);
  CHECK_EQ(client_store.find(user)->last_counter, 10U);
  CHECK_EQ(client_store.find(user)->failure_count, 1U);
}

void testWireTransportAndFlagCodec() {
  TokenStore store;
  const GatewayConfig config = makeConfig(4, 5);
  const Bytes seed = seedFor("wire-seed");
  const std::string user = "wire-user";
  const std::string nas = "nas-wire";
  store.provision(user, seed, 10, config);

  GatewayServer server(store, config, deterministicRandom);
  TokenPeer peer(TokenCredential{user, seed, 12, 8}, nas, config,
                 deterministicRandom);

  Frame initial = server.start(user);
  Frame decoded_initial = decodeFrame(encodeFrame(initial));
  const ClientOutcome first = peer.handle(decoded_initial);
  CHECK(first.reply.has_value());

  const Bytes first_wire = encodeFrame(*first.reply);
  const ServerOutcome proof = server.handleWire(first_wire, nas);
  CHECK_EQ(proof.error, ErrorCode::None);

  const Frame decoded_proof = decodeFrame(encodeFrame(proof.frame));
  const ClientOutcome client_proof = peer.handle(decoded_proof);
  CHECK(client_proof.reply.has_value());
  const Bytes client_wire = encodeFrame(*client_proof.reply);
  const ServerOutcome success = server.handleWire(client_wire, nas);
  CHECK(success.authenticated);

  const Frame decoded_success = decodeFrame(encodeFrame(success.frame));
  const ClientOutcome final_client = peer.handle(decoded_success);
  CHECK(final_client.authenticated);
  CHECK_EQ(store.find(user)->last_counter, 12U);

  Frame flags_frame;
  flags_frame.flags.long_length = true;
  flags_frame.flags.more_fragments = true;
  flags_frame.flags.resync = true;
  flags_frame.state = FrameState::Notification;
  flags_frame.attributes.push_back(
      {AttributeType::ErrorInfo,
       encodeBe32(static_cast<std::uint32_t>(ErrorCode::AuthenticationFailed))});
  const Frame decoded_flags = decodeFrame(encodeFrame(flags_frame));
  CHECK(decoded_flags.flags.long_length);
  CHECK(decoded_flags.flags.more_fragments);
  CHECK(decoded_flags.flags.resync);
  CHECK(decoded_flags.state == FrameState::Notification);
}

}  // namespace

int main() {
  testCryptoVectors();
  testNormalMutualAuthentication();
  testWindowForwardAndReplayRejection();
  testOverlappingSessionsCannotConsumeCounterTwice();
  testResynchronizationWithTwoAdjacentOtps();
  testResyncBruteForceLocking();
  testChannelBindingMismatch();
  testStateAndAttributeBoundaryRejection();
  testMacTamperingRejected();
  testWireTransportAndFlagCodec();

  if (g_check_failures == 0) {
    std::cout << "eap_potp tests passed\n";
    return 0;
  }
  std::cerr << g_check_failures << " eap_potp check(s) failed\n";
  return 1;
}
