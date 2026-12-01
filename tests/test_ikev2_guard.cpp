#include "test_harness.hpp"
#include "packet_factory.hpp"

#include "ikev2_guard/ikev2_guard.hpp"
#include "sha256.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace ikev2test {

std::vector<TestCase>& testRegistry() {
  static std::vector<TestCase> registry;
  return registry;
}

} // namespace ikev2test

using namespace ikev2guard;
using namespace ikev2test;

namespace {

constexpr std::array<std::uint8_t, 32> kTestCookieSecret = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
    0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
    0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f};

constexpr std::uint64_t kTestInitiatorSpi = 0x1122334455667788ULL;
constexpr std::uint64_t kEstablishedResponderSpi = 0x99aabbccddeeff00ULL;

FlowEndpoint flow4500() {
  FlowEndpoint flow;
  flow.source_ip = IpAddress::ipv4(203, 0, 113, 7);
  flow.source_port = 51234;
  flow.destination_port = 4500;
  return flow;
}

FlowEndpoint flow500() {
  FlowEndpoint flow;
  flow.source_ip = IpAddress::ipv4(198, 51, 100, 9);
  flow.source_port = 45000;
  flow.destination_port = 500;
  return flow;
}

GuardConfig cookieEnabledConfig(const CookieAuthority& authority) {
  GuardConfig config;
  config.cookie_protection = true;
  config.cookie_authority = authority;
  return config;
}

GuardConfig cookieDisabledConfig() {
  GuardConfig config;
  config.cookie_protection = false;
  return config;
}

std::vector<PayloadSpec> initChainWithCookie(const std::vector<std::uint8_t>& cookie) {
  return {
      PayloadSpec{kPayloadNotify, false,
                  buildNotifyBody(kCookieNotifyType, cookie)},
      PayloadSpec{kPayloadSa, false, buildSaBody({strongIkeProposal()})},
      PayloadSpec{kPayloadKeyExchange, false,
                  buildKeBody(kDhEcp256, deterministicKeData(1))},
      PayloadSpec{kPayloadNonce, false,
                  buildNonceBody(deterministicNonce(7))},
  };
}

std::vector<PayloadSpec> initChainWithoutCookie(const ProposalSpec& proposal) {
  return {
      PayloadSpec{kPayloadSa, false, buildSaBody({proposal})},
      PayloadSpec{kPayloadKeyExchange, false,
                  buildKeBody(kDhEcp256, deterministicKeData(2))},
      PayloadSpec{kPayloadNonce, false,
                  buildNonceBody(deterministicNonce(9))},
  };
}

std::vector<std::uint8_t> buildInitPacket(
    const std::vector<PayloadSpec>& payloads, bool marker = false,
    std::uint64_t responder_spi = 0, std::uint32_t message_id = 0,
    std::uint8_t flags = 0x08U, std::uint32_t length_override = 0U) {
  IkeMessageSpec spec;
  spec.initiator_spi = kTestInitiatorSpi;
  spec.responder_spi = responder_spi;
  spec.exchange_type = kExchangeIkeSaInit;
  spec.flags = flags;
  spec.message_id = message_id;
  spec.payloads = payloads;
  spec.prepend_non_esp_marker = marker;
  spec.length_override = length_override;
  return buildIkeMessage(spec);
}

std::vector<std::uint8_t> buildChildPacket(
    std::uint32_t message_id, const std::vector<PayloadSpec>& payloads,
    std::uint8_t exchange = kExchangeCreateChildSa) {
  IkeMessageSpec spec;
  spec.initiator_spi = kTestInitiatorSpi;
  spec.responder_spi = kEstablishedResponderSpi;
  spec.exchange_type = exchange;
  spec.flags = 0x08U;
  spec.message_id = message_id;
  spec.payloads = payloads;
  return buildIkeMessage(spec);
}

std::vector<PayloadSpec> childTsPayloads(
    const std::vector<TsSpec>& tsi, const std::vector<TsSpec>& tsr) {
  std::vector<PayloadSpec> payloads;
  payloads.push_back(PayloadSpec{
      kPayloadSa, false, buildSaBody({strongEspProposal()})});
  payloads.push_back(PayloadSpec{
      kPayloadNonce, false, buildNonceBody(deterministicNonce(11))});
  payloads.push_back(PayloadSpec{kPayloadTsi, false, buildTsBody(tsi)});
  payloads.push_back(PayloadSpec{kPayloadTsr, false, buildTsBody(tsr)});
  return payloads;
}

std::string toHex(const std::uint8_t* data, std::size_t length) {
  static const char* digits = "0123456789abcdef";
  std::string result;
  result.resize(length * 2U);
  for (std::size_t i = 0; i < length; ++i) {
    result[i * 2U] = digits[(data[i] >> 4) & 0x0fU];
    result[i * 2U + 1U] = digits[data[i] & 0x0fU];
  }
  return result;
}

} // namespace

// ---------------------------------------------------------------------------
// Cryptographic primitives (also validates the cookie MAC implementation)
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_sha256_and_hmac_vectors) {
  std::uint8_t digest[32] = {};
  const char* abc = "abc";
  crypto::sha256(reinterpret_cast<const std::uint8_t*>(abc), 3U, digest);
  IKE_CHECK(runner,
            toHex(digest, 32) ==
                "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  const std::array<std::uint8_t, 20> hmac_key = {
      0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b,
      0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b};
  const char* data = "Hi There";
  std::uint8_t mac[32] = {};
  crypto::hmacSha256(hmac_key.data(), hmac_key.size(),
                     reinterpret_cast<const std::uint8_t*>(data), 8U, mac);
  IKE_CHECK(runner,
            toHex(mac, 32) ==
                "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
}

// ---------------------------------------------------------------------------
// IP / CIDR policy helpers
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_ip_and_cidr_parsing) {
  const IpAddress v4 = IpAddress::parse("10.1.2.3");
  IKE_CHECK(runner, v4.family == 4);
  IKE_CHECK(runner, v4.toString() == "10.1.2.3");
  IKE_CHECK(runner, IpAddress::parse("not-an-ip").family == 0);
  IKE_CHECK(runner, IpAddress::parse("10.1.2.999").family == 0);

  const IpAddress v6 = IpAddress::parse("fd00:1::2");
  IKE_CHECK(runner, v6.family == 6);
  IKE_CHECK(runner, v6.bytes[0] == 0xfd);
  IKE_CHECK(runner, v6.bytes[1] == 0x00);
  IKE_CHECK(runner, v6.bytes[2] == 0x00);
  IKE_CHECK(runner, v6.bytes[3] == 0x01);
  IKE_CHECK(runner, v6.bytes[14] == 0x00);
  IKE_CHECK(runner, v6.bytes[15] == 0x02);

  Cidr lan;
  IKE_CHECK(runner, Cidr::parse("10.0.0.0/8", lan));
  IKE_CHECK(runner, lan.contains(IpAddress::ipv4(10, 255, 255, 255)));
  IKE_CHECK(runner, !lan.contains(IpAddress::ipv4(11, 0, 0, 1)));
  IKE_CHECK(runner, !Cidr::parse("10.0.0.0/33", lan));

  Cidr ula;
  IKE_CHECK(runner, Cidr::parse("fd00::/8", ula));
  IKE_CHECK(runner, ula.contains(IpAddress::parse("fd00:abcd::1")));
  IKE_CHECK(runner, !ula.contains(IpAddress::parse("2001:db8::1")));

  IKE_CHECK(runner,
            IpAddress::ipv4(10, 0, 0, 1).compareTo(
                IpAddress::ipv4(10, 0, 0, 2)) < 0);
  IKE_CHECK(runner,
            IpAddress::ipv4(10, 0, 0, 2).compareTo(
                IpAddress::ipv4(10, 0, 0, 1)) > 0);
}

// ---------------------------------------------------------------------------
// Stateless cookie binding
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_cookie_authority_binding) {
  const CookieAuthority authority(kTestCookieSecret);
  const FlowEndpoint flow = flow4500();
  const std::vector<std::uint8_t> cookie =
      authority.issue(flow, kTestInitiatorSpi);
  IKE_CHECK(runner, cookie.size() == CookieAuthority::kCookieLength);
  IKE_CHECK(runner,
            authority.verify(cookie, flow, kTestInitiatorSpi) ==
                CookieAuthority::VerifyStatus::Valid);

  FlowEndpoint other_ip = flow;
  other_ip.source_ip = IpAddress::ipv4(198, 51, 100, 9);
  IKE_CHECK(runner,
            authority.verify(cookie, other_ip, kTestInitiatorSpi) ==
                CookieAuthority::VerifyStatus::BadSignature);

  FlowEndpoint other_port = flow;
  other_port.source_port = 9999;
  IKE_CHECK(runner,
            authority.verify(cookie, other_port, kTestInitiatorSpi) ==
                CookieAuthority::VerifyStatus::BadSignature);

  IKE_CHECK(runner,
            authority.verify(cookie, flow, 0xdeadbeefdeadbeefULL) ==
                CookieAuthority::VerifyStatus::BadSignature);

  std::vector<std::uint8_t> tampered = cookie;
  tampered[0] = static_cast<std::uint8_t>(tampered[0] ^ 0x01U);
  IKE_CHECK(runner,
            authority.verify(tampered, flow, kTestInitiatorSpi) ==
                CookieAuthority::VerifyStatus::BadSignature);

  std::vector<std::uint8_t> short_cookie(cookie.begin(), cookie.begin() + 16);
  IKE_CHECK(runner,
            authority.verify(short_cookie, flow, kTestInitiatorSpi) ==
                CookieAuthority::VerifyStatus::WrongLength);

  std::array<std::uint8_t, 32> secret2{};
  for (std::size_t i = 0; i < secret2.size(); ++i) {
    secret2[i] = static_cast<std::uint8_t>(0xff - i);
  }
  const CookieAuthority different_authority(secret2);
  IKE_CHECK(runner,
            different_authority.verify(cookie, flow, kTestInitiatorSpi) ==
                CookieAuthority::VerifyStatus::BadSignature);
}

// ---------------------------------------------------------------------------
// Positive: compliant IKE_SA_INIT over UDP/4500 with valid cookie + marker
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_compliant_sa_init_udp4500_with_cookie) {
  const CookieAuthority authority(kTestCookieSecret);
  const FlowEndpoint flow = flow4500();
  const std::vector<std::uint8_t> cookie =
      authority.issue(flow, kTestInitiatorSpi);
  const std::vector<std::uint8_t> packet =
      buildInitPacket(initChainWithCookie(cookie), /*marker=*/true);

  GuardConfig config = cookieEnabledConfig(authority);
  Ikev2Gate gate(config);
  const GuardVerdict verdict = gate.inspectUdpPayload(packet, flow);
  IKE_CHECK(runner, verdict.accepted());
  if (!verdict.accepted()) {
    std::printf("    detail: %s (%s)\n", verdict.detail.c_str(),
                errorCodeName(verdict.code));
  }
  IKE_CHECK(runner, verdict.code == ErrorCode::Ok);
  IKE_CHECK(runner, verdict.message.marker_bytes == 4U);
  IKE_CHECK(runner, verdict.message.payloads.size() == 4U);
  IKE_CHECK(runner,
            verdict.message.header.exchange_type == kExchangeIkeSaInit);
  IKE_CHECK(runner, verdict.message.header.responder_spi == 0U);
  IKE_CHECK(runner, verdict.message.header.message_id == 0U);
  IKE_CHECK(runner, verdict.message.leading_notify != nullptr);
  IKE_CHECK(runner,
            verdict.message.leading_notify->notify_type == kCookieNotifyType);
  IKE_CHECK(runner, verdict.message.sa.proposals.size() == 1U);
  IKE_CHECK(runner, verdict.message.sa.proposals[0].transforms.size() == 4U);
  IKE_CHECK(runner, verdict.message.key_exchange != nullptr);
  IKE_CHECK(runner, verdict.message.nonce != nullptr);
}

// ---------------------------------------------------------------------------
// Positive: compliant IKE_SA_INIT over UDP/500 without cookie enforcement
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_compliant_sa_init_udp500_no_cookie_mode) {
  const FlowEndpoint flow = flow500();
  const std::vector<std::uint8_t> packet =
      buildInitPacket(initChainWithoutCookie(strongIkeProposal()));

  GuardConfig config = cookieDisabledConfig();
  const GuardVerdict verdict =
      inspectUdpDatagram(packet.data(), packet.size(), flow, config);
  IKE_CHECK(runner, verdict.accepted());
  if (!verdict.accepted()) {
    std::printf("    detail: %s (%s)\n", verdict.detail.c_str(),
                errorCodeName(verdict.code));
  }
  IKE_CHECK(runner, verdict.message.marker_bytes == 0U);
  IKE_CHECK(runner, packet.size() == verdict.message.header.length);
}

// ---------------------------------------------------------------------------
// Positive: compliant CREATE_CHILD_SA with in-policy TSi/TSr + replay flow
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_compliant_create_child_sa_and_replay) {
  const FlowEndpoint flow = flow500();
  const std::vector<TsSpec> tsi = {ipv4Ts(10, 1, 2, 0, 10, 1, 2, 255)};
  const std::vector<TsSpec> tsr = {ipv4Ts(10, 3, 4, 0, 10, 3, 4, 255)};

  GuardConfig config = cookieDisabledConfig();
  Ikev2Gate gate(config);

  const std::vector<std::uint8_t> first =
      buildChildPacket(1U, childTsPayloads(tsi, tsr));
  const GuardVerdict first_verdict = gate.inspectUdpPayload(first, flow);
  IKE_CHECK(runner, first_verdict.accepted());
  if (!first_verdict.accepted()) {
    std::printf("    detail: %s (%s)\n", first_verdict.detail.c_str(),
                errorCodeName(first_verdict.code));
  }

  const std::vector<std::uint8_t> second =
      buildChildPacket(2U, childTsPayloads(tsi, tsr));
  const GuardVerdict second_verdict = gate.inspectUdpPayload(second, flow);
  IKE_CHECK(runner, second_verdict.accepted());

  const std::vector<std::uint8_t> replayed =
      buildChildPacket(1U, childTsPayloads(tsi, tsr));
  const GuardVerdict replay_verdict = gate.inspectUdpPayload(replayed, flow);
  IKE_CHECK(runner, !replay_verdict.accepted());
  IKE_CHECK(runner, replay_verdict.code == ErrorCode::ReplayMessageId);

  const std::vector<std::uint8_t> newer =
      buildChildPacket(3U, childTsPayloads(tsi, tsr));
  const GuardVerdict newer_verdict = gate.inspectUdpPayload(newer, flow);
  IKE_CHECK(runner, newer_verdict.accepted());
  IKE_CHECK(runner, gate.replayTracker().trackedSaCount() == 1U);
}

// ---------------------------------------------------------------------------
// Positive: compliant IKE_AUTH carrying authorized IPv4/IPv6 selectors
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_compliant_ike_auth_mixed_family_ts) {
  const FlowEndpoint flow = flow500();
  const std::vector<TsSpec> tsi = {
      ipv4Ts(192, 168, 10, 0, 192, 168, 10, 255, 1024, 65535)};
  const std::array<std::uint8_t, 16> v6_start =
      ipv6Bytes(0xfd00, 0x0001, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000);
  const std::array<std::uint8_t, 16> v6_end =
      ipv6Bytes(0xfd00, 0x0001, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0xffff);
  const std::vector<TsSpec> tsr = {ipv6Ts(v6_start, v6_end, 0, 65535)};

  std::vector<PayloadSpec> payloads;
  payloads.push_back(PayloadSpec{
      kPayloadIdi, false, buildIdBody(1U, {192, 168, 10, 1})});
  payloads.push_back(PayloadSpec{kPayloadTsi, false, buildTsBody(tsi)});
  payloads.push_back(PayloadSpec{kPayloadTsr, false, buildTsBody(tsr)});

  const std::vector<std::uint8_t> packet =
      buildChildPacket(1U, payloads, kExchangeIkeAuth);
  GuardConfig config = cookieDisabledConfig();
  MessageIdReplayTracker tracker;
  const GuardVerdict verdict =
      inspectUdpDatagram(packet.data(), packet.size(), flow, config, &tracker);
  IKE_CHECK(runner, verdict.accepted());
  if (!verdict.accepted()) {
    std::printf("    detail: %s (%s)\n", verdict.detail.c_str(),
                errorCodeName(verdict.code));
  }
  IKE_CHECK(runner, verdict.message.idi != nullptr);
  IKE_CHECK(runner, verdict.message.tsi != nullptr);
  IKE_CHECK(runner, verdict.message.tsr != nullptr);
  IKE_CHECK(runner, tracker.trackedSaCount() == 1U);
}

// ---------------------------------------------------------------------------
// Unknown payload handling: critical fails closed, non-critical is skipped
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_unknown_critical_payload_rejected) {
  const FlowEndpoint flow = flow500();

  std::vector<PayloadSpec> critical_chain = initChainWithoutCookie(
      strongIkeProposal());
  critical_chain.insert(critical_chain.begin() + 1,
                        PayloadSpec{99U, true, {0xaa, 0xbb, 0xcc}});
  const std::vector<std::uint8_t> critical_packet =
      buildInitPacket(critical_chain);
  const GuardVerdict critical_verdict =
      inspectUdpDatagram(critical_packet.data(), critical_packet.size(), flow,
                         cookieDisabledConfig());
  IKE_CHECK(runner, !critical_verdict.accepted());
  IKE_CHECK(runner,
            critical_verdict.code == ErrorCode::UnknownCriticalPayload);

  std::vector<PayloadSpec> optional_chain = initChainWithoutCookie(
      strongIkeProposal());
  optional_chain.insert(optional_chain.begin() + 1,
                         PayloadSpec{99U, false, {0xaa, 0xbb, 0xcc}});
  const std::vector<std::uint8_t> optional_packet =
      buildInitPacket(optional_chain);
  const GuardVerdict optional_verdict =
      inspectUdpDatagram(optional_packet.data(), optional_packet.size(), flow,
                         cookieDisabledConfig());
  IKE_CHECK(runner, optional_verdict.accepted());
  if (!optional_verdict.accepted()) {
    std::printf("    detail: %s (%s)\n", optional_verdict.detail.c_str(),
                errorCodeName(optional_verdict.code));
  }
}

// ---------------------------------------------------------------------------
// Cryptographic downgrade rejection
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_weak_cipher_suites_rejected) {
  const FlowEndpoint flow = flow500();
  const std::uint16_t weak_encr_ids[] = {kEncrDes, kEncr3Des, kEncrNull,
                                         kEncrDesIv64, kEncrDesIv32};
  for (std::uint16_t weak_id : weak_encr_ids) {
    ProposalSpec proposal;
    proposal.transforms.push_back(
        TransformSpec{kTransformEncryption, weak_id, {}});
    const std::vector<std::uint8_t> packet =
        buildInitPacket(initChainWithoutCookie(proposal));
    const GuardVerdict verdict =
        inspectUdpDatagram(packet.data(), packet.size(), flow,
                           cookieDisabledConfig());
    IKE_CHECK(runner, !verdict.accepted());
    IKE_CHECK(runner, verdict.code == ErrorCode::WeakCipherSuite);
  }

  ProposalSpec mixed;
  mixed.transforms.push_back(
      TransformSpec{kTransformEncryption, kEncrAesGcm16, {}});
  mixed.transforms.push_back(
      TransformSpec{kTransformEncryption, kEncr3Des, {}});
  const std::vector<std::uint8_t> mixed_packet =
      buildInitPacket(initChainWithoutCookie(mixed));
  const GuardVerdict mixed_verdict =
      inspectUdpDatagram(mixed_packet.data(), mixed_packet.size(), flow,
                         cookieDisabledConfig());
  IKE_CHECK(runner, mixed_verdict.code == ErrorCode::WeakCipherSuite);
}

IKE_TEST_CASE(test_weak_integrity_suites_rejected) {
  const FlowEndpoint flow = flow500();
  const std::uint16_t weak_integ_ids[] = {kIntegHmacMd596, kIntegHmacSha196};
  for (std::uint16_t weak_id : weak_integ_ids) {
    ProposalSpec proposal;
    proposal.transforms.push_back(
        TransformSpec{kTransformEncryption, kEncrAesGcm16, {}});
    proposal.transforms.push_back(
        TransformSpec{kTransformIntegrity, weak_id, {}});
    proposal.transforms.push_back(
        TransformSpec{kTransformDh, kDhEcp256, {}});
    const std::vector<std::uint8_t> packet =
        buildInitPacket(initChainWithoutCookie(proposal));
    const GuardVerdict verdict =
        inspectUdpDatagram(packet.data(), packet.size(), flow,
                           cookieDisabledConfig());
    IKE_CHECK(runner, verdict.code == ErrorCode::WeakIntegritySuite);
  }
}

IKE_TEST_CASE(test_weak_dh_groups_rejected) {
  const FlowEndpoint flow = flow500();
  const std::uint16_t weak_groups[] = {kDhModp768, kDhModp1024,
                                        kDhModp1536};
  for (std::uint16_t weak_group : weak_groups) {
    ProposalSpec proposal;
    proposal.transforms.push_back(
        TransformSpec{kTransformEncryption, kEncrAesGcm16, {}});
    proposal.transforms.push_back(
        TransformSpec{kTransformIntegrity, kIntegHmacSha256128, {}});
    proposal.transforms.push_back(
        TransformSpec{kTransformDh, weak_group, {}});
    const std::vector<std::uint8_t> packet =
        buildInitPacket(initChainWithoutCookie(proposal));
    const GuardVerdict verdict =
        inspectUdpDatagram(packet.data(), packet.size(), flow,
                           cookieDisabledConfig());
    IKE_CHECK(runner, verdict.code == ErrorCode::WeakDhGroup);
  }

  // A weak group advertised by the KE payload itself is also rejected.
  std::vector<PayloadSpec> chain = initChainWithoutCookie(strongIkeProposal());
  chain[1].body = buildKeBody(kDhModp1024, deterministicKeData(3));
  const std::vector<std::uint8_t> ke_packet = buildInitPacket(chain);
  const GuardVerdict ke_verdict =
      inspectUdpDatagram(ke_packet.data(), ke_packet.size(), flow,
                         cookieDisabledConfig());
  IKE_CHECK(runner, ke_verdict.code == ErrorCode::WeakDhGroup);
}

// ---------------------------------------------------------------------------
// Cookie missing / forged / misplaced
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_missing_cookie_rejected) {
  const CookieAuthority authority(kTestCookieSecret);
  const FlowEndpoint flow = flow4500();
  const std::vector<std::uint8_t> packet =
      buildInitPacket(initChainWithoutCookie(strongIkeProposal()),
                      /*marker=*/true);
  const GuardVerdict verdict =
      inspectUdpDatagram(packet.data(), packet.size(), flow,
                         cookieEnabledConfig(authority));
  IKE_CHECK(runner, !verdict.accepted());
  IKE_CHECK(runner, verdict.code == ErrorCode::CookieNotFirstPayload);

  std::vector<PayloadSpec> leading_other_notify;
  leading_other_notify.push_back(PayloadSpec{
      kPayloadNotify, false,
      buildNotifyBody(16384U, {0x01})}); // INITIAL_CONTACT, not COOKIE
  leading_other_notify.push_back(PayloadSpec{
      kPayloadSa, false, buildSaBody({strongIkeProposal()})});
  leading_other_notify.push_back(PayloadSpec{
      kPayloadKeyExchange, false,
      buildKeBody(kDhEcp256, deterministicKeData(1))});
  leading_other_notify.push_back(PayloadSpec{
      kPayloadNonce, false, buildNonceBody(deterministicNonce(7))});
  const std::vector<std::uint8_t> other_notify_packet =
      buildInitPacket(leading_other_notify, true);
  const GuardVerdict other_verdict =
      inspectUdpDatagram(other_notify_packet.data(),
                         other_notify_packet.size(), flow,
                         cookieEnabledConfig(authority));
  IKE_CHECK(runner, other_verdict.code == ErrorCode::CookieMissing);
}

IKE_TEST_CASE(test_forged_and_misbound_cookie_rejected) {
  const CookieAuthority authority(kTestCookieSecret);
  const FlowEndpoint flow = flow4500();

  const std::vector<std::uint8_t> random_cookie(32, 0x77);
  const std::vector<std::uint8_t> forged_packet =
      buildInitPacket(initChainWithCookie(random_cookie), true);
  const GuardVerdict forged =
      inspectUdpDatagram(forged_packet.data(), forged_packet.size(), flow,
                         cookieEnabledConfig(authority));
  IKE_CHECK(runner, !forged.accepted());
  IKE_CHECK(runner, forged.code == ErrorCode::CookieBindingMismatch);

  FlowEndpoint other_flow = flow;
  other_flow.source_ip = IpAddress::ipv4(198, 51, 100, 9);
  const std::vector<std::uint8_t> foreign_cookie =
      authority.issue(other_flow, kTestInitiatorSpi);
  const std::vector<std::uint8_t> foreign_packet =
      buildInitPacket(initChainWithCookie(foreign_cookie), true);
  const GuardVerdict foreign =
      inspectUdpDatagram(foreign_packet.data(), foreign_packet.size(), flow,
                         cookieEnabledConfig(authority));
  IKE_CHECK(runner, foreign.code == ErrorCode::CookieBindingMismatch);

  const std::vector<std::uint8_t> wrong_spi_cookie =
      authority.issue(flow, 0x0102030405060708ULL);
  const std::vector<std::uint8_t> wrong_spi_packet =
      buildInitPacket(initChainWithCookie(wrong_spi_cookie), true);
  const GuardVerdict wrong_spi =
      inspectUdpDatagram(wrong_spi_packet.data(), wrong_spi_packet.size(),
                         flow, cookieEnabledConfig(authority));
  IKE_CHECK(runner, wrong_spi.code == ErrorCode::CookieBindingMismatch);

  const std::vector<std::uint8_t> short_cookie(20, 0x01);
  const std::vector<std::uint8_t> short_packet =
      buildInitPacket(initChainWithCookie(short_cookie), true);
  const GuardVerdict short_verdict =
      inspectUdpDatagram(short_packet.data(), short_packet.size(), flow,
                         cookieEnabledConfig(authority));
  IKE_CHECK(runner, short_verdict.code == ErrorCode::CookieInvalid);
}

IKE_TEST_CASE(test_cookie_must_lead_chain) {
  const CookieAuthority authority(kTestCookieSecret);
  const FlowEndpoint flow = flow4500();
  const std::vector<std::uint8_t> cookie =
      authority.issue(flow, kTestInitiatorSpi);

  std::vector<PayloadSpec> chain;
  chain.push_back(PayloadSpec{kPayloadSa, false,
                              buildSaBody({strongIkeProposal()})});
  chain.push_back(PayloadSpec{kPayloadNotify, false,
                              buildNotifyBody(kCookieNotifyType, cookie)});
  chain.push_back(PayloadSpec{kPayloadKeyExchange, false,
                              buildKeBody(kDhEcp256,
                                          deterministicKeData(1))});
  chain.push_back(PayloadSpec{kPayloadNonce, false,
                              buildNonceBody(deterministicNonce(7))});
  const std::vector<std::uint8_t> packet = buildInitPacket(chain, true);
  const GuardVerdict verdict =
      inspectUdpDatagram(packet.data(), packet.size(), flow,
                         cookieEnabledConfig(authority));
  IKE_CHECK(runner, verdict.code == ErrorCode::CookieNotFirstPayload);
}

// ---------------------------------------------------------------------------
// Traffic Selector authorization and ordering
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_traffic_selector_out_of_policy_rejected) {
  const FlowEndpoint flow = flow500();
  GuardConfig config = cookieDisabledConfig();

  const std::vector<TsSpec> public_v4 = {
      ipv4Ts(8, 8, 8, 0, 8, 8, 8, 255)};
  const std::vector<std::uint8_t> packet_v4 =
      buildChildPacket(4U, childTsPayloads(public_v4, public_v4));
  const GuardVerdict v4_verdict =
      inspectUdpDatagram(packet_v4.data(), packet_v4.size(), flow, config);
  IKE_CHECK(runner, !v4_verdict.accepted());
  IKE_CHECK(runner,
            v4_verdict.code == ErrorCode::TsAddressNotAuthorized);

  const std::array<std::uint8_t, 16> v6_start =
      ipv6Bytes(0x2001, 0x0db8, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
                 0x0000);
  const std::array<std::uint8_t, 16> v6_end =
      ipv6Bytes(0x2001, 0x0db8, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
                 0xffff);
  const std::vector<TsSpec> public_v6 = {ipv6Ts(v6_start, v6_end)};
  const std::vector<std::uint8_t> packet_v6 =
      buildChildPacket(5U, childTsPayloads(public_v6, public_v6));
  const GuardVerdict v6_verdict =
      inspectUdpDatagram(packet_v6.data(), packet_v6.size(), flow, config);
  IKE_CHECK(runner, v6_verdict.code == ErrorCode::TsAddressNotAuthorized);

  // Interval crossing the whitelist boundary is not fully contained.
  const std::vector<TsSpec> crossing = {
      ipv4Ts(10, 255, 255, 0, 11, 0, 0, 255)};
  const std::vector<std::uint8_t> crossing_packet =
      buildChildPacket(6U, childTsPayloads(crossing, crossing));
  const GuardVerdict crossing_verdict =
      inspectUdpDatagram(crossing_packet.data(), crossing_packet.size(), flow,
                         config);
  IKE_CHECK(runner,
            crossing_verdict.code == ErrorCode::TsAddressNotAuthorized);

  // Fail-closed when the whitelist is empty.
  GuardConfig empty_policy = cookieDisabledConfig();
  empty_policy.traffic.authorized_cidrs.clear();
  const std::vector<TsSpec> private_ts = {ipv4Ts(10, 0, 0, 0, 10, 0, 0, 255)};
  const std::vector<std::uint8_t> private_packet =
      buildChildPacket(7U, childTsPayloads(private_ts, private_ts));
  const GuardVerdict empty_verdict =
      inspectUdpDatagram(private_packet.data(), private_packet.size(), flow,
                         empty_policy);
  IKE_CHECK(runner,
            empty_verdict.code == ErrorCode::TsAddressNotAuthorized);
}

IKE_TEST_CASE(test_traffic_selector_reversed_ranges_rejected) {
  const FlowEndpoint flow = flow500();
  const GuardConfig config = cookieDisabledConfig();

  const std::vector<TsSpec> reversed_addr = {
      ipv4Ts(10, 1, 2, 255, 10, 1, 2, 0)};
  const std::vector<std::uint8_t> addr_packet =
      buildChildPacket(8U, childTsPayloads(reversed_addr,
                                            {ipv4Ts(10, 1, 2, 0,
                                                    10, 1, 2, 255)}));
  const GuardVerdict addr_verdict =
      inspectUdpDatagram(addr_packet.data(), addr_packet.size(), flow, config);
  IKE_CHECK(runner, addr_verdict.code == ErrorCode::TsRangeReversed);

  const std::vector<TsSpec> reversed_ports = {
      ipv4Ts(10, 1, 2, 0, 10, 1, 2, 255, 1000, 100)};
  const std::vector<std::uint8_t> port_packet =
      buildChildPacket(9U, childTsPayloads(reversed_ports,
                                           {ipv4Ts(10, 1, 2, 0,
                                                   10, 1, 2, 255)}));
  const GuardVerdict port_verdict =
      inspectUdpDatagram(port_packet.data(), port_packet.size(), flow, config);
  IKE_CHECK(runner, port_verdict.code == ErrorCode::TsPortRangeReversed);

  const std::array<std::uint8_t, 16> big =
      ipv6Bytes(0xfd00, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
                0x0100);
  const std::array<std::uint8_t, 16> small =
      ipv6Bytes(0xfd00, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
                0x00ff);
  const std::vector<TsSpec> reversed_v6 = {ipv6Ts(big, small)};
  const std::vector<std::uint8_t> v6_packet =
      buildChildPacket(10U, childTsPayloads(reversed_v6, reversed_v6));
  const GuardVerdict v6_verdict =
      inspectUdpDatagram(v6_packet.data(), v6_packet.size(), flow, config);
  IKE_CHECK(runner, v6_verdict.code == ErrorCode::TsRangeReversed);
}

// ---------------------------------------------------------------------------
// Replay tracker unit semantics
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_message_id_replay_tracker) {
  MessageIdReplayTracker tracker;
  IKE_CHECK(runner,
            tracker.observe(kTestInitiatorSpi, kEstablishedResponderSpi, 1U) ==
                MessageIdReplayTracker::Decision::Accepted);
  IKE_CHECK(runner,
            tracker.observe(kTestInitiatorSpi, kEstablishedResponderSpi, 1U) ==
                MessageIdReplayTracker::Decision::Replayed);
  IKE_CHECK(runner,
            tracker.observe(kTestInitiatorSpi, kEstablishedResponderSpi, 2U) ==
                MessageIdReplayTracker::Decision::Accepted);
  IKE_CHECK(runner,
            tracker.observe(kTestInitiatorSpi, kEstablishedResponderSpi, 1U) ==
                MessageIdReplayTracker::Decision::Replayed);
  IKE_CHECK(runner,
            tracker.observe(kTestInitiatorSpi, kEstablishedResponderSpi, 100U) ==
                MessageIdReplayTracker::Decision::Accepted);
  IKE_CHECK(runner, tracker.trackedSaCount() == 1U);
  IKE_CHECK(runner,
            tracker.observe(0xaaaaULL, kEstablishedResponderSpi, 1U) ==
                MessageIdReplayTracker::Decision::Accepted);
  IKE_CHECK(runner, tracker.trackedSaCount() == 2U);
  tracker.clear();
  IKE_CHECK(runner, tracker.trackedSaCount() == 0U);
}

// ---------------------------------------------------------------------------
// Wire framing strictness
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_header_and_length_framing) {
  const FlowEndpoint flow = flow500();
  const GuardConfig config = cookieDisabledConfig();

  const std::vector<std::uint8_t> too_short(10, 0);
  GuardVerdict short_verdict =
      inspectUdpDatagram(too_short.data(), too_short.size(), flow, config);
  IKE_CHECK(runner, short_verdict.code == ErrorCode::IkeHeaderTruncated);

  std::vector<std::uint8_t> bad_version =
      buildInitPacket(initChainWithoutCookie(strongIkeProposal()));
  bad_version[17] = 0x10U; // Version byte offset in IKE header
  GuardVerdict version_verdict =
      inspectUdpDatagram(bad_version.data(), bad_version.size(), flow, config);
  IKE_CHECK(runner, version_verdict.code == ErrorCode::BadVersion);

  const std::vector<std::uint8_t> below_header =
      buildInitPacket({}, false, 0, 0, 0x08U, 27U);
  GuardVerdict below_verdict =
      inspectIkeBuffer(below_header.data(), below_header.size(), flow, config);
  IKE_CHECK(runner, below_verdict.code == ErrorCode::LengthBelowHeader);

  const std::vector<std::uint8_t> length_mismatch =
      buildInitPacket({}, false, 0, 0, 0x08U, 30U);
  GuardVerdict mismatch_verdict = inspectIkeBuffer(
      length_mismatch.data(), length_mismatch.size(), flow, config);
  IKE_CHECK(runner, mismatch_verdict.code == ErrorCode::LengthMismatch);
}

IKE_TEST_CASE(test_payload_chain_framing_errors) {
  const FlowEndpoint flow = flow500();
  const GuardConfig config = cookieDisabledConfig();

  // 28-byte header declares Length=30 but only 2 payload bytes follow.
  ByteWriter truncated_header;
  truncated_header.writeU64(kTestInitiatorSpi);
  truncated_header.writeU64(0);
  truncated_header.writeU8(kPayloadSa);
  truncated_header.writeU8(kIkeVersion);
  truncated_header.writeU8(kExchangeIkeSaInit);
  truncated_header.writeU8(0x08U);
  truncated_header.writeU32(0);
  truncated_header.writeU32(30U);
  truncated_header.writeU8(0x00U);
  truncated_header.writeU8(0x00U);
  std::vector<std::uint8_t> truncated = truncated_header.take();
  GuardVerdict v1 = inspectIkeBuffer(truncated.data(), truncated.size(), flow,
                                     config);
  IKE_CHECK(runner, v1.code == ErrorCode::PayloadHeaderTruncated);

  // Payload Length = 2 (< 4).
  ByteWriter small_payload;
  small_payload.writeU64(kTestInitiatorSpi);
  small_payload.writeU64(0);
  small_payload.writeU8(kPayloadSa);
  small_payload.writeU8(kIkeVersion);
  small_payload.writeU8(kExchangeIkeSaInit);
  small_payload.writeU8(0x08U);
  small_payload.writeU32(0);
  small_payload.writeU32(32U);
  small_payload.writeU8(kPayloadNone);
  small_payload.writeU8(0x00U);
  small_payload.writeU16(2U);
  std::vector<std::uint8_t> small = small_payload.take();
  GuardVerdict v2 = inspectIkeBuffer(small.data(), small.size(), flow, config);
  IKE_CHECK(runner, v2.code == ErrorCode::PayloadLengthTooSmall);

  // Payload declares 32 bytes but only 8 remain inside Length=36.
  ByteWriter out_of_bounds;
  out_of_bounds.writeU64(kTestInitiatorSpi);
  out_of_bounds.writeU64(0);
  out_of_bounds.writeU8(kPayloadSa);
  out_of_bounds.writeU8(kIkeVersion);
  out_of_bounds.writeU8(kExchangeIkeSaInit);
  out_of_bounds.writeU8(0x08U);
  out_of_bounds.writeU32(0);
  out_of_bounds.writeU32(36U);
  out_of_bounds.writeU8(kPayloadNone);
  out_of_bounds.writeU8(0x00U);
  out_of_bounds.writeU16(32U);
  out_of_bounds.writeU32(0);
  std::vector<std::uint8_t> oob = out_of_bounds.take();
  GuardVerdict v3 = inspectIkeBuffer(oob.data(), oob.size(), flow, config);
  IKE_CHECK(runner, v3.code == ErrorCode::PayloadOutOfBounds);

  // Last payload closes at offset 32 (Next=0, Length=4) but Length=36
  // leaves four trailing bytes: chain does not close.
  ByteWriter unclosed;
  unclosed.writeU64(kTestInitiatorSpi);
  unclosed.writeU64(0);
  unclosed.writeU8(kPayloadNonce);
  unclosed.writeU8(kIkeVersion);
  unclosed.writeU8(kExchangeIkeSaInit);
  unclosed.writeU8(0x08U);
  unclosed.writeU32(0);
  unclosed.writeU32(36U);
  unclosed.writeU8(kPayloadNone);
  unclosed.writeU8(0x00U);
  unclosed.writeU16(4U);
  unclosed.writeU32(0x11223344U);
  std::vector<std::uint8_t> unclosed_packet = unclosed.take();
  GuardVerdict v4 = inspectIkeBuffer(unclosed_packet.data(),
                                      unclosed_packet.size(), flow, config);
  IKE_CHECK(runner, v4.code == ErrorCode::ChainLengthNotClosed);

  // Last payload header points at another payload but no header remains.
  ByteWriter dangling_next;
  dangling_next.writeU64(kTestInitiatorSpi);
  dangling_next.writeU64(0);
  dangling_next.writeU8(kPayloadNonce);
  dangling_next.writeU8(kIkeVersion);
  dangling_next.writeU8(kExchangeIkeSaInit);
  dangling_next.writeU8(0x08U);
  dangling_next.writeU32(0);
  dangling_next.writeU32(32U);
  dangling_next.writeU8(kPayloadNotify); // next type after this payload
  dangling_next.writeU8(0x00U);
  dangling_next.writeU16(4U);
  std::vector<std::uint8_t> dangling = dangling_next.take();
  GuardVerdict v5 = inspectIkeBuffer(dangling.data(), dangling.size(), flow,
                                      config);
  IKE_CHECK(runner, v5.code == ErrorCode::PayloadHeaderTruncated);
}

IKE_TEST_CASE(test_non_esp_marker_enforcement_on_4500) {
  const FlowEndpoint flow = flow4500();
  const GuardConfig config = cookieDisabledConfig();
  const std::vector<std::uint8_t> ike =
      buildInitPacket(initChainWithoutCookie(strongIkeProposal()));

  // Valid zero marker accepted (cookie protection disabled here).
  std::vector<std::uint8_t> marked = ike;
  marked.insert(marked.begin(), 4U, 0x00U);
  GuardVerdict ok_verdict =
      inspectUdpDatagram(marked.data(), marked.size(), flow, config);
  IKE_CHECK(runner, ok_verdict.accepted());

  // Non-zero marker rejected.
  std::vector<std::uint8_t> bad_marker = ike;
  bad_marker.insert(bad_marker.begin(), 4U, 0x01U);
  GuardVerdict bad_verdict =
      inspectUdpDatagram(bad_marker.data(), bad_marker.size(), flow, config);
  IKE_CHECK(runner, bad_verdict.code == ErrorCode::NonEspMarkerInvalid);

  // Plain IKE bytes on port 4500 look like a missing marker.
  GuardVerdict missing_verdict =
      inspectUdpDatagram(ike.data(), ike.size(), flow, config);
  IKE_CHECK(runner, missing_verdict.code == ErrorCode::NonEspMarkerInvalid);

  // Datagram shorter than the marker.
  const std::vector<std::uint8_t> tiny(2, 0);
  GuardVerdict tiny_verdict =
      inspectUdpDatagram(tiny.data(), tiny.size(), flow, config);
  IKE_CHECK(runner, tiny_verdict.code == ErrorCode::NonEspMarkerInvalid);
}

// ---------------------------------------------------------------------------
// SA / Proposal / Transform closure and marker checks
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_sa_nesting_marker_closure) {
  const FlowEndpoint flow = flow500();
  const GuardConfig config = cookieDisabledConfig();

  // One Proposal whose Last Substruc=1 although it is the only Proposal and
  // its length closes the SA body.
  ByteWriter proposal_marker;
  proposal_marker.writeU8(1U);  // Last Substruc: more follows
  proposal_marker.writeU8(0U);
  proposal_marker.writeU16(16U); // 8 proposal header + 8 transform
  proposal_marker.writeU8(1U);   // Proposal number
  proposal_marker.writeU8(1U);   // Protocol IKE
  proposal_marker.writeU8(0U);   // SPI size
  proposal_marker.writeU8(1U);   // one Transform
  proposal_marker.writeU8(0U);   // Transform Last: last
  proposal_marker.writeU8(0U);
  proposal_marker.writeU16(8U);
  proposal_marker.writeU8(kTransformEncryption);
  proposal_marker.writeU8(0U);
  proposal_marker.writeU16(kEncrAesGcm16);
  std::vector<std::uint8_t> bad_marker_body = proposal_marker.take();
  std::vector<PayloadSpec> chain = {
      PayloadSpec{kPayloadSa, false, bad_marker_body}};
  const std::vector<std::uint8_t> packet = buildInitPacket(chain);
  GuardVerdict verdict =
      inspectUdpDatagram(packet.data(), packet.size(), flow, config);
  IKE_CHECK(runner, !verdict.accepted());
  IKE_CHECK(runner,
            verdict.code == ErrorCode::MalformedProposal ||
                verdict.code == ErrorCode::MalformedTransform);

  // Proposal declares two Transforms but the first Transform claims to be
  // the last: marker/count inconsistency.
  ByteWriter transform_marker;
  transform_marker.writeU8(0U); // Proposal last
  transform_marker.writeU8(0U);
  transform_marker.writeU16(24U); // 8 + 8 + 8
  transform_marker.writeU8(1U);
  transform_marker.writeU8(3U); // ESP
  transform_marker.writeU8(0U);
  transform_marker.writeU8(2U); // two transforms
  transform_marker.writeU8(0U); // Transform 1 claims last (wrong)
  transform_marker.writeU8(0U);
  transform_marker.writeU16(8U);
  transform_marker.writeU8(kTransformEncryption);
  transform_marker.writeU8(0U);
  transform_marker.writeU16(kEncrAesCbc);
  transform_marker.writeU8(0U); // Transform 2 last
  transform_marker.writeU8(0U);
  transform_marker.writeU16(8U);
  transform_marker.writeU8(kTransformIntegrity);
  transform_marker.writeU8(0U);
  transform_marker.writeU16(kIntegHmacSha256128);
  std::vector<std::uint8_t> bad_transform_body = transform_marker.take();
  std::vector<PayloadSpec> chain2 = {
      PayloadSpec{kPayloadSa, false, bad_transform_body}};
  const std::vector<std::uint8_t> packet2 = buildInitPacket(chain2);
  GuardVerdict verdict2 =
      inspectUdpDatagram(packet2.data(), packet2.size(), flow, config);
  IKE_CHECK(runner, verdict2.code == ErrorCode::MalformedTransform);

  // Transform length escapes the Proposal.
  ByteWriter overflow;
  overflow.writeU8(0U);
  overflow.writeU8(0U);
  overflow.writeU16(20U); // proposal length
  overflow.writeU8(1U);
  overflow.writeU8(1U);
  overflow.writeU8(0U);
  overflow.writeU8(1U);
  overflow.writeU8(0U);
  overflow.writeU8(0U);
  overflow.writeU16(16U); // transform claims 16 but only 12 remain in proposal
  overflow.writeU8(kTransformEncryption);
  overflow.writeU8(0U);
  overflow.writeU16(kEncrAesGcm16);
  overflow.writeU32(0);
  std::vector<std::uint8_t> overflow_body = overflow.take();
  std::vector<PayloadSpec> chain3 = {
      PayloadSpec{kPayloadSa, false, overflow_body}};
  const std::vector<std::uint8_t> packet3 = buildInitPacket(chain3);
  GuardVerdict verdict3 =
      inspectUdpDatagram(packet3.data(), packet3.size(), flow, config);
  IKE_CHECK(runner, verdict3.code == ErrorCode::MalformedTransform);
}

IKE_TEST_CASE(test_transform_attribute_encodings) {
  const FlowEndpoint flow = flow500();
  const GuardConfig config = cookieDisabledConfig();

  // Fixed-form attribute: Attribute Type 14 (KEY_LENGTH) with the format bit
  // clear, so the following 16 bits are the inline value (128 bits).
  ProposalSpec fixed_attr_proposal;
  fixed_attr_proposal.transforms.push_back(TransformSpec{
      kTransformEncryption, kEncrAesCbc, {0x00, 0x0e, 0x00, 0x80}});
  const std::vector<std::uint8_t> fixed_packet =
      buildInitPacket(initChainWithoutCookie(fixed_attr_proposal));
  const GuardVerdict fixed_verdict = inspectUdpDatagram(
      fixed_packet.data(), fixed_packet.size(), flow, config);
  IKE_CHECK(runner, fixed_verdict.accepted());
  if (!fixed_verdict.accepted()) {
    std::printf("    fixed-attr detail: %s (%s)\n",
                fixed_verdict.detail.c_str(),
                errorCodeName(fixed_verdict.code));
  }

  // Variable-form KEY_LENGTH attribute with a 2-byte value (256 bits).
  ProposalSpec variable_attr_proposal;
  variable_attr_proposal.transforms.push_back(TransformSpec{
      kTransformEncryption, kEncrAesCbc, keyLengthAttribute(256)});
  variable_attr_proposal.transforms.push_back(
      TransformSpec{kTransformIntegrity, kIntegHmacSha256128, {}});
  variable_attr_proposal.transforms.push_back(
      TransformSpec{kTransformDh, kDhEcp256, {}});
  const std::vector<std::uint8_t> variable_packet =
      buildInitPacket(initChainWithoutCookie(variable_attr_proposal));
  const GuardVerdict variable_verdict = inspectUdpDatagram(
      variable_packet.data(), variable_packet.size(), flow, config);
  IKE_CHECK(runner, variable_verdict.accepted());

  // Truncated attribute header (3 bytes where 4 are required).
  ProposalSpec truncated_attr_proposal;
  truncated_attr_proposal.transforms.push_back(TransformSpec{
      kTransformEncryption, kEncrAesCbc, {0x80, 0x0e, 0x00}});
  const std::vector<std::uint8_t> truncated_packet =
      buildInitPacket(initChainWithoutCookie(truncated_attr_proposal));
  const GuardVerdict truncated_verdict = inspectUdpDatagram(
      truncated_packet.data(), truncated_packet.size(), flow, config);
  IKE_CHECK(runner,
            truncated_verdict.code == ErrorCode::MalformedTransform);
}

IKE_TEST_CASE(test_duplicate_core_payloads_rejected) {
  const FlowEndpoint flow = flow500();
  const GuardConfig config = cookieDisabledConfig();
  const std::vector<std::uint8_t> sa_body = buildSaBody({strongIkeProposal()});

  std::vector<PayloadSpec> duplicate_sa = {
      PayloadSpec{kPayloadSa, false, sa_body},
      PayloadSpec{kPayloadSa, false, sa_body},
      PayloadSpec{kPayloadKeyExchange, false,
                  buildKeBody(kDhEcp256, deterministicKeData(1))},
      PayloadSpec{kPayloadNonce, false, buildNonceBody(deterministicNonce(1))},
  };
  const std::vector<std::uint8_t> packet_sa = buildInitPacket(duplicate_sa);
  GuardVerdict sa_verdict =
      inspectUdpDatagram(packet_sa.data(), packet_sa.size(), flow, config);
  IKE_CHECK(runner, sa_verdict.code == ErrorCode::DuplicateCorePayload);

  std::vector<PayloadSpec> duplicate_nonce = initChainWithoutCookie(
      strongIkeProposal());
  duplicate_nonce.push_back(PayloadSpec{
      kPayloadNonce, false, buildNonceBody(deterministicNonce(2))});
  const std::vector<std::uint8_t> packet_nonce =
      buildInitPacket(duplicate_nonce);
  GuardVerdict nonce_verdict =
      inspectUdpDatagram(packet_nonce.data(), packet_nonce.size(), flow, config);
  IKE_CHECK(runner, nonce_verdict.code == ErrorCode::DuplicateCorePayload);
}

// ---------------------------------------------------------------------------
// IKE_SA_INIT header invariants
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_sa_init_header_invariants) {
  const FlowEndpoint flow = flow500();
  const GuardConfig config = cookieDisabledConfig();
  const auto chain = initChainWithoutCookie(strongIkeProposal());

  const std::vector<std::uint8_t> bad_rsp_spi =
      buildInitPacket(chain, false, 0x0102030405060708ULL, 0);
  GuardVerdict rsp_verdict =
      inspectUdpDatagram(bad_rsp_spi.data(), bad_rsp_spi.size(), flow, config);
  IKE_CHECK(runner,
            rsp_verdict.code ==
                ErrorCode::IkeSaInitResponderSpiNotZero);

  const std::vector<std::uint8_t> bad_msg_id =
      buildInitPacket(chain, false, 0, 5U);
  GuardVerdict id_verdict =
      inspectUdpDatagram(bad_msg_id.data(), bad_msg_id.size(), flow, config);
  IKE_CHECK(runner, id_verdict.code == ErrorCode::IkeSaInitMessageIdNotZero);

  const std::vector<std::uint8_t> no_initiator_flag =
      buildInitPacket(chain, false, 0, 0, 0x00U);
  GuardVerdict flag_verdict = inspectUdpDatagram(
      no_initiator_flag.data(), no_initiator_flag.size(), flow, config);
  IKE_CHECK(runner, flag_verdict.code == ErrorCode::BadInitiatorFlag);
}

// ---------------------------------------------------------------------------
// Gate with an externally supplied replay tracker
// ---------------------------------------------------------------------------

IKE_TEST_CASE(test_gate_with_external_replay_tracker) {
  const FlowEndpoint flow = flow500();
  const std::vector<TsSpec> ts = {ipv4Ts(172, 16, 0, 0, 172, 31, 255, 255)};
  GuardConfig config = cookieDisabledConfig();
  MessageIdReplayTracker external;
  config.replay_tracker = &external;
  Ikev2Gate gate(config);

  const std::vector<std::uint8_t> packet =
      buildChildPacket(11U, childTsPayloads(ts, ts));
  GuardVerdict verdict = gate.inspectUdpPayload(packet, flow);
  IKE_CHECK(runner, verdict.accepted());
  IKE_CHECK(runner, external.trackedSaCount() == 1U);
  IKE_CHECK(runner, gate.replayTracker().trackedSaCount() == 0U);
}

int main() {
  const std::vector<ikev2test::TestCase>& registry =
      ikev2test::testRegistry();
  int total_checks = 0;
  int total_failures = 0;
  int failed_cases = 0;

  for (const ikev2test::TestCase& test_case : registry) {
    ikev2test::TestRunner runner;
    std::printf("[ RUN  ] %s\n", test_case.name);
    test_case.function(runner);
    total_checks += runner.checks;
    total_failures += runner.failures;
    if (runner.failures != 0) {
      ++failed_cases;
      std::printf("[ FAIL ] %s (%d failed checks)\n", test_case.name,
                  runner.failures);
    } else {
      std::printf("[ PASS ] %s (%d checks)\n", test_case.name, runner.checks);
    }
  }

  std::printf("\n=== %zu test cases, %d checks, %d failed checks, %d failed "
              "cases ===\n",
              registry.size(), total_checks, total_failures, failed_cases);
  return total_failures == 0 ? 0 : 1;
}
