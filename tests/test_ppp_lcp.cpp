#include "ppp_lcp.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace ppp_lcp;

namespace {

int g_checks = 0;
int g_failures = 0;

void checkFailure(const char* file, int line, const std::string& expression) {
  ++g_failures;
  std::cerr << "CHECK failed: " << file << ':' << line << " " << expression
            << '\n';
}

#define CHECK(condition)                                                      \
  do {                                                                         \
    ++g_checks;                                                                \
    if (!(condition)) {                                                        \
      checkFailure(__FILE__, __LINE__, #condition);                           \
    }                                                                          \
  } while (0)

#define CHECK_EQ(actual, expected)                                             \
  do {                                                                         \
    ++g_checks;                                                                \
    if (!((actual) == (expected))) {                                            \
      checkFailure(__FILE__, __LINE__,                                        \
                    std::string(#actual " == " #expected));                    \
    }                                                                          \
  } while (0)

LcpNegotiationConfig makeTestConfig(std::uint32_t magic,
                                    bool offerAuthentication = false) {
  LcpNegotiationConfig config;
  config.local_mru = 1500;
  config.local_accm = 0x000A0000u;
  config.fixed_magic = magic;
  config.rng_seed = 0x123456789ABCDEF0ULL;
  config.offer_authentication = offerAuthentication;
  config.authentication_protocol = PPP_PROTOCOL_PAP;
  config.authentication_data.clear();
  config.supported_authentication = {PPP_PROTOCOL_PAP, PPP_PROTOCOL_CHAP};
  config.nak_reject_limit = 2;
  config.loop_match_limit = 2;
  return config;
}

bool decodeRawLcp(const ByteVector& rawFrame, LcpPacket& packet) {
  HdlcDecoder decoder;
  std::vector<ByteVector> frames = decoder.decode(rawFrame);
  if (frames.size() != 1) {
    return false;
  }
  std::uint16_t protocol = 0;
  ByteVector information;
  if (!parsePppFrame(frames.front(), protocol, information) ||
      protocol != PPP_PROTOCOL_LCP) {
    return false;
  }
  return LcpPacket::parse(information, packet);
}

void testFcsAndHdlcFraming() {
  CHECK_EQ(static_cast<std::uint16_t>(
               fcs16(reinterpret_cast<const std::uint8_t*>("123456789"), 9,
                     0xFFFF) ^
               0xFFFFu),
           static_cast<std::uint16_t>(0x906E));

  const ByteVector pppFrame =
      buildPppFrame(PPP_PROTOCOL_LCP, ByteVector{0x01, 0x02, 0x03});
  const ByteVector raw = hdlcEncode(pppFrame, 0);
  CHECK_EQ(raw.front(), HDLC_FLAG);
  CHECK_EQ(raw.back(), HDLC_FLAG);

  HdlcDecoder decoder;
  std::vector<ByteVector> decoded = decoder.decode(raw);
  CHECK_EQ(decoded.size(), 1U);
  CHECK(decoded.size() == 1 && decoded.front() == pppFrame);
  CHECK_EQ(decoder.stats().acceptedFrames, 1U);
  CHECK_EQ(decoder.stats().fcsErrors, 0U);

  ByteVector allOctets;
  for (unsigned value = 0; value < 256; ++value) {
    allOctets.push_back(static_cast<std::uint8_t>(value));
  }
  const ByteVector allEncoded = hdlcEncode(allOctets, 0xFFFFFFFFu);
  HdlcDecoder allDecoder;
  std::vector<ByteVector> allDecoded = allDecoder.decode(allEncoded);
  CHECK_EQ(allDecoded.size(), 1U);
  CHECK(allDecoded.size() == 1 && allDecoded.front() == allOctets);
  CHECK_EQ(allDecoder.stats().acceptedFrames, 1U);

  for (std::size_t index = 1; index + 1 < allEncoded.size(); ++index) {
    CHECK(allEncoded[index] >= 0x20);
  }

  const ByteVector accmZero = hdlcEncode(pppFrame, 0);
  bool rawControlPresent = false;
  for (std::size_t index = 1; index + 1 < accmZero.size(); ++index) {
    if (accmZero[index] == 0x03) {
      rawControlPresent = true;
    }
  }
  CHECK(rawControlPresent);

  ByteVector corrupted = raw;
  corrupted[corrupted.size() / 2] =
      static_cast<std::uint8_t>(corrupted[corrupted.size() / 2] ^ 0xFF);
  HdlcDecoder corruptDecoder;
  std::vector<ByteVector> corruptFrames = corruptDecoder.decode(corrupted);
  CHECK(corruptFrames.empty());
  CHECK(corruptDecoder.stats().fcsErrors +
            corruptDecoder.stats().escapeErrors +
            corruptDecoder.stats().shortFrames !=
        0U);

  HdlcDecoder streamDecoder;
  ByteVector streamed;
  for (std::uint8_t octet : raw) {
    std::vector<ByteVector> chunk = streamDecoder.decode(ByteVector{octet});
    if (!chunk.empty()) {
      streamed = chunk.front();
    }
  }
  CHECK(streamed == pppFrame);

  const ByteVector badEscape = {HDLC_FLAG, HDLC_ESCAPE, 0x00, HDLC_FLAG};
  HdlcDecoder escapeDecoder;
  CHECK(escapeDecoder.decode(badEscape).empty());
  CHECK_EQ(escapeDecoder.stats().escapeErrors, 1U);
}

void testLcpPacketAndOptions() {
  const LcpPacket request = LcpPacket::makeConfigure(
      LcpCode::ConfigureRequest, 0x21,
      {makeMruOption(1492), makeAccmOption(0x000A0000u),
       makeMagicOption(0x12345678u),
       makeAuthenticationOption(PPP_PROTOCOL_PAP)});

  const ByteVector bytes = request.serialize();
  LcpPacket parsed;
  std::string error;
  CHECK(LcpPacket::parse(bytes, parsed, &error));
  CHECK_EQ(parsed.code, static_cast<std::uint8_t>(LcpCode::ConfigureRequest));
  CHECK_EQ(parsed.identifier, 0x21);
  CHECK_EQ(parsed.options.size(), 4U);

  std::uint16_t mru = 0;
  std::uint32_t accm = 0;
  std::uint32_t magic = 0;
  CHECK(optionMruValue(parsed.options[0], mru));
  CHECK_EQ(mru, 1492);
  CHECK(optionAccmValue(parsed.options[1], accm));
  CHECK_EQ(accm, 0x000A0000u);
  CHECK(optionMagicValue(parsed.options[2], magic));
  CHECK_EQ(magic, 0x12345678u);
  CHECK_EQ(parsed.options[3].type,
           static_cast<std::uint8_t>(LcpOptionType::AuthenticationProtocol));
  CHECK_EQ(readBe16(parsed.options[3].value.data()), PPP_PROTOCOL_PAP);
  CHECK_EQ(parsed.options[3].length, 4);

  ByteVector truncated = bytes;
  truncated.resize(bytes.size() - 1);
  CHECK(!LcpPacket::parse(truncated, parsed));

  const ByteVector overrunOption = {1, 1, 0, 6, 1, 20};
  CHECK(!LcpPacket::parse(overrunOption, parsed));

  const ByteVector shortLength = {1, 1, 0, 3};
  CHECK(!LcpPacket::parse(shortLength, parsed));
}

void testConcurrentPairConverges() {
  LcpMachine a(makeTestConfig(0x11111111u, true), LcpMachineConfig{});
  LcpMachine b(makeTestConfig(0x22222222u, true), LcpMachineConfig{});

  a.open();
  a.lowerUp();
  b.open();
  b.lowerUp();

  bool converged = false;
  for (int round = 0; round < 30; ++round) {
    std::vector<LcpPacket> fromA = a.drainOutgoing();
    for (const LcpPacket& packet : fromA) {
      b.receiveLcp(packet);
    }
    std::vector<LcpPacket> fromB = b.drainOutgoing();
    for (const LcpPacket& packet : fromB) {
      a.receiveLcp(packet);
    }
    if (a.state() == LcpState::Opened && b.state() == LcpState::Opened) {
      converged = true;
      break;
    }
  }

  CHECK(converged);
  CHECK_EQ(a.state(), LcpState::Opened);
  CHECK_EQ(b.state(), LcpState::Opened);
  CHECK_EQ(a.peerParameters().magic, 0x22222222u);
  CHECK_EQ(b.peerParameters().magic, 0x11111111u);
  CHECK_EQ(a.peerParameters().mru, 1500);
  CHECK_EQ(b.peerParameters().mru, 1500);
  CHECK_EQ(a.peerParameters().accm, 0x000A0000u);
  CHECK_EQ(b.peerParameters().accm, 0x000A0000u);
  CHECK_EQ(a.peerParameters().authentication_protocol, PPP_PROTOCOL_PAP);
  CHECK_EQ(b.peerParameters().authentication_protocol, PPP_PROTOCOL_PAP);
  CHECK(a.stats().configure_requests_sent >= 1);
  CHECK(b.stats().configure_requests_sent >= 1);
  CHECK(a.stats().configure_acks_sent >= 1);
  CHECK(b.stats().configure_acks_sent >= 1);
}

void testAuthenticationNegotiation() {
  LcpNegotiationConfig chapOnly = makeTestConfig(0xABCDEF01u);
  chapOnly.supported_authentication = {PPP_PROTOCOL_CHAP};
  chapOnly.preferred_authentication = PPP_PROTOCOL_CHAP;
  chapOnly.authentication_data = {0x05};
  LcpNegotiator negotiator(chapOnly);

  const LcpPacket papRequest = LcpPacket::makeConfigure(
      LcpCode::ConfigureRequest, 7,
      {makeAuthenticationOption(PPP_PROTOCOL_PAP)});
  PeerRequestDecision nakDecision = negotiator.evaluatePeerRequest(papRequest);
  CHECK_EQ(nakDecision.response_code, LcpCode::ConfigureNak);
  CHECK_EQ(nakDecision.response_options.size(), 1U);
  CHECK_EQ(nakDecision.response_options.front().type,
           static_cast<std::uint8_t>(LcpOptionType::AuthenticationProtocol));
  CHECK_EQ(nakDecision.response_options.front().length, 5);
  CHECK_EQ(readBe16(nakDecision.response_options.front().value.data()),
           PPP_PROTOCOL_CHAP);
  CHECK_EQ(nakDecision.response_options.front().value[2], 0x05);

  LcpNegotiator supportedNegotiator(makeTestConfig(0xABCDEF02u, true));
  PeerRequestDecision papAck =
      supportedNegotiator.evaluatePeerRequest(papRequest);
  CHECK_EQ(papAck.response_code, LcpCode::ConfigureAck);
  CHECK_EQ(papAck.response_options.size(), 1U);
  CHECK_EQ(papAck.peer.authentication_protocol, PPP_PROTOCOL_PAP);

  const LcpPacket unknownAuthRequest = LcpPacket::makeConfigure(
      LcpCode::ConfigureRequest, 8,
      {makeAuthenticationOption(0x1234, ByteVector{0x01})});
  PeerRequestDecision rejectDecision =
      supportedNegotiator.evaluatePeerRequest(unknownAuthRequest);
  CHECK_EQ(rejectDecision.response_code, LcpCode::ConfigureReject);
  CHECK_EQ(rejectDecision.response_options.size(), 1U);
  CHECK_EQ(readBe16(rejectDecision.response_options.front().value.data()),
           0x1234);

  LcpOption malformedAuth;
  malformedAuth.type =
      static_cast<std::uint8_t>(LcpOptionType::AuthenticationProtocol);
  malformedAuth.length = 3;
  malformedAuth.value = {0xC0};
  const LcpPacket malformedAuthRequest = LcpPacket::makeConfigure(
      LcpCode::ConfigureRequest, 9, {malformedAuth});
  PeerRequestDecision malformedDecision =
      supportedNegotiator.evaluatePeerRequest(malformedAuthRequest);
  CHECK_EQ(malformedDecision.response_code, LcpCode::ConfigureReject);
  CHECK_EQ(malformedDecision.response_options.size(), 1U);
}

void testStaleIdentifierIsolation() {
  LcpMachine machine(makeTestConfig(0x33333333u), LcpMachineConfig{});
  machine.open();
  machine.lowerUp();

  std::vector<LcpPacket> initial = machine.drainOutgoing();
  CHECK_EQ(initial.size(), 1U);
  CHECK_EQ(initial.front().code,
           static_cast<std::uint8_t>(LcpCode::ConfigureRequest));
  CHECK_EQ(initial.front().identifier, 1);
  CHECK_EQ(machine.currentRequestIdentifier(), 1);
  CHECK_EQ(machine.state(), LcpState::ReqSent);

  machine.receiveLcp(LcpPacket::makeConfigure(LcpCode::ConfigureAck, 0x7F, {}));
  CHECK_EQ(machine.state(), LcpState::ReqSent);
  CHECK_EQ(machine.stats().stale_identifiers, 1U);
  CHECK(machine.drainOutgoing().empty());

  machine.receiveLcp(LcpPacket::makeConfigure(LcpCode::ConfigureAck, 1, {}));
  CHECK_EQ(machine.state(), LcpState::AckRcvd);

  machine.receiveLcp(LcpPacket::makeConfigure(LcpCode::ConfigureAck, 1, {}));
  CHECK_EQ(machine.state(), LcpState::AckRcvd);
  CHECK_EQ(machine.stats().duplicate_responses, 1U);

  const LcpPacket peerRequest = LcpPacket::makeConfigure(
      LcpCode::ConfigureRequest, 0x40,
      {makeMruOption(1500), makeAccmOption(0xFFFFFFFFu),
       makeMagicOption(0x44444444u)});
  machine.receiveLcp(peerRequest);
  CHECK_EQ(machine.state(), LcpState::Opened);

  std::vector<LcpPacket> responses = machine.drainOutgoing();
  CHECK_EQ(responses.size(), 1U);
  CHECK_EQ(responses.front().code,
           static_cast<std::uint8_t>(LcpCode::ConfigureAck));
  CHECK_EQ(responses.front().identifier, 0x40);
}

void testNakLimitConvertsToReject() {
  LcpNegotiationConfig config = makeTestConfig(0x55555555u);
  config.minimum_peer_mru = 128;
  config.preferred_peer_mru = 1500;
  config.nak_reject_limit = 2;
  LcpMachine machine(config, LcpMachineConfig{});
  machine.open();
  machine.lowerUp();
  machine.drainOutgoing();

  std::vector<int> responseCodes;
  for (int repetition = 0; repetition < 3; ++repetition) {
    const LcpPacket badRequest = LcpPacket::makeConfigure(
        LcpCode::ConfigureRequest, static_cast<std::uint8_t>(10 + repetition),
        {makeMruOption(10), makeMagicOption(0x66666666u)});
    machine.receiveLcp(badRequest);
    std::vector<LcpPacket> output = machine.drainOutgoing();
    CHECK_EQ(output.size(), 1U);
    CHECK_EQ(output.front().identifier,
             static_cast<std::uint8_t>(10 + repetition));
    responseCodes.push_back(static_cast<int>(output.front().code));

    if (output.front().code ==
        static_cast<std::uint8_t>(LcpCode::ConfigureNak)) {
      std::uint16_t suggestedMru = 0;
      CHECK_EQ(output.front().options.size(), 1U);
      CHECK(optionMruValue(output.front().options.front(), suggestedMru));
      CHECK_EQ(suggestedMru, 1500);
    } else {
      CHECK_EQ(output.front().code,
               static_cast<std::uint8_t>(LcpCode::ConfigureReject));
      std::uint16_t rejectedMru = 0;
      CHECK_EQ(output.front().options.size(), 1U);
      CHECK(optionMruValue(output.front().options.front(), rejectedMru));
      CHECK_EQ(rejectedMru, 10);
    }
  }

  CHECK_EQ(responseCodes[0], static_cast<int>(LcpCode::ConfigureNak));
  CHECK_EQ(responseCodes[1], static_cast<int>(LcpCode::ConfigureNak));
  CHECK_EQ(responseCodes[2], static_cast<int>(LcpCode::ConfigureReject));
  CHECK_EQ(machine.state(), LcpState::ReqSent);
}

void testReceivedNakChangesIdentifier() {
  LcpMachine machine(makeTestConfig(0x77777777u), LcpMachineConfig{});
  machine.open();
  machine.lowerUp();
  std::vector<LcpPacket> initial = machine.drainOutgoing();
  CHECK_EQ(initial.size(), 1U);
  CHECK_EQ(initial.front().identifier, 1);

  const LcpPacket nak = LcpPacket::makeConfigure(
      LcpCode::ConfigureNak, 1,
      {makeMagicOption(0x88888888u), makeMruOption(1400)});
  machine.receiveLcp(nak);

  std::vector<LcpPacket> replacement = machine.drainOutgoing();
  CHECK_EQ(replacement.size(), 1U);
  CHECK_EQ(replacement.front().code,
           static_cast<std::uint8_t>(LcpCode::ConfigureRequest));
  CHECK_EQ(replacement.front().identifier, 2);
  CHECK_EQ(machine.negotiator().currentMagic(), 0x88888888u);

  std::uint16_t offeredMru = 0;
  for (const LcpOption& option : replacement.front().options) {
    std::uint16_t value = 0;
    if (optionMruValue(option, value)) {
      offeredMru = value;
    }
  }
  CHECK_EQ(offeredMru, 1400);

  machine.receiveLcp(LcpPacket::makeConfigure(LcpCode::ConfigureAck, 1, {}));
  CHECK_EQ(machine.stats().stale_identifiers, 1U);
  CHECK_EQ(machine.state(), LcpState::ReqSent);

  machine.receiveLcp(LcpPacket::makeConfigure(LcpCode::ConfigureAck, 2, {}));
  CHECK_EQ(machine.state(), LcpState::AckRcvd);
}

void testRestartTimerRetransmissionAndFailure() {
  LcpMachineConfig config;
  config.restart_timeout_ms = 1000;
  config.max_configure_transmissions = 3;
  LcpMachine machine(makeTestConfig(0x99999999u), config);
  machine.open();
  machine.lowerUp();
  const std::vector<LcpPacket> first = machine.drainOutgoing();
  CHECK_EQ(first.size(), 1U);

  machine.advanceTime(999);
  CHECK(machine.drainOutgoing().empty());
  CHECK_EQ(machine.state(), LcpState::ReqSent);

  machine.advanceTime(1);
  std::vector<LcpPacket> retransmission1 = machine.drainOutgoing();
  CHECK_EQ(retransmission1.size(), 1U);
  CHECK_EQ(retransmission1.front().identifier, first.front().identifier);
  CHECK_EQ(retransmission1.front().serialize(), first.front().serialize());

  machine.advanceTime(1000);
  std::vector<LcpPacket> retransmission2 = machine.drainOutgoing();
  CHECK_EQ(retransmission2.size(), 1U);
  CHECK_EQ(retransmission2.front().identifier, first.front().identifier);

  machine.advanceTime(1000);
  CHECK(machine.drainOutgoing().empty());
  CHECK_EQ(machine.state(), LcpState::Stopped);
  CHECK_EQ(machine.stats().timeout_exhausted, 1U);
}

void testEndpointRejectAndMalformedOptions() {
  LcpEndpoint endpoint(makeTestConfig(0xAAAAAAAAu), LcpMachineConfig{});
  endpoint.open();
  endpoint.lowerUp();
  endpoint.takeRawOutput();

  LcpOption unknownOption;
  unknownOption.type = 99;
  unknownOption.length = 3;
  unknownOption.value = {0xAA};
  const LcpPacket unknownRequest = LcpPacket::makeConfigure(
      LcpCode::ConfigureRequest, 0x01, {unknownOption});
  const ByteVector unknownRaw = hdlcEncode(
      buildPppFrame(PPP_PROTOCOL_LCP, unknownRequest.serialize()),
      0xFFFFFFFFu);
  endpoint.feedBytes(unknownRaw);

  std::vector<ByteVector> output = endpoint.takeRawOutput();
  CHECK_EQ(output.size(), 1U);
  LcpPacket response;
  CHECK(decodeRawLcp(output.front(), response));
  CHECK_EQ(response.code,
           static_cast<std::uint8_t>(LcpCode::ConfigureReject));
  CHECK_EQ(response.identifier, 0x01);
  CHECK_EQ(response.options.size(), 1U);
  CHECK_EQ(response.options.front().type, 99);

  const ByteVector malformedLcp = {1, 2, 0, 6, 1, 20};
  const ByteVector malformedRaw = hdlcEncode(
      buildPppFrame(PPP_PROTOCOL_LCP, malformedLcp), 0xFFFFFFFFu);
  endpoint.feedBytes(malformedRaw);
  CHECK_EQ(endpoint.malformedLcpPackets(), 1U);
  CHECK(endpoint.takeRawOutput().empty());
}

void testRawLoopbackIsDetectedAndTerminates() {
  LcpNegotiationConfig negotiation = makeTestConfig(0xCAFE1234u);
  negotiation.loop_match_limit = 2;
  LcpMachineConfig machineConfig;
  machineConfig.restart_timeout_ms = 1000;
  LcpEndpoint endpoint(negotiation, machineConfig);

  endpoint.open();
  endpoint.lowerUp();

  int steps = 0;
  while (endpoint.state() != LcpState::Stopped &&
         endpoint.state() != LcpState::Closed && steps < 100) {
    std::vector<ByteVector> frames = endpoint.takeRawOutput();
    if (frames.empty()) {
      break;
    }
    for (const ByteVector& frame : frames) {
      endpoint.feedBytes(frame);
    }
    ++steps;
  }

  CHECK_EQ(endpoint.state(), LcpState::Stopped);
  CHECK(endpoint.machine().stats().loopback_detections >= 2);
  CHECK_EQ(endpoint.decoder().stats().fcsErrors, 0U);
  CHECK_EQ(endpoint.decoder().stats().escapeErrors, 0U);
  CHECK(steps <= 10);
}

void testRawPairEchoAndTermination() {
  LcpEndpoint a(makeTestConfig(0x12340001u, true), LcpMachineConfig{});
  LcpEndpoint b(makeTestConfig(0x12340002u, true), LcpMachineConfig{});

  std::vector<ByteVector> wireAToB;
  std::vector<ByteVector> wireBToA;

  auto pumpOnce = [&]() {
    std::vector<ByteVector> fromA = a.takeRawOutput();
    for (const ByteVector& frame : fromA) {
      wireAToB.push_back(frame);
      b.feedBytes(frame);
    }
    std::vector<ByteVector> fromB = b.takeRawOutput();
    for (const ByteVector& frame : fromB) {
      wireBToA.push_back(frame);
      a.feedBytes(frame);
    }
  };

  a.open();
  a.lowerUp();
  b.open();
  b.lowerUp();

  for (int round = 0; round < 30; ++round) {
    pumpOnce();
    if (a.state() == LcpState::Opened && b.state() == LcpState::Opened) {
      break;
    }
  }

  CHECK_EQ(a.state(), LcpState::Opened);
  CHECK_EQ(b.state(), LcpState::Opened);
  CHECK(wireAToB.size() >= 2U);
  CHECK(wireBToA.size() >= 2U);

  ByteVector concatenated;
  concatenated.reserve(wireAToB.size() * 64 + wireBToA.size() * 64);
  for (const ByteVector& frame : wireAToB) {
    concatenated.insert(concatenated.end(), frame.begin(), frame.end());
  }
  for (const ByteVector& frame : wireBToA) {
    concatenated.insert(concatenated.end(), frame.begin(), frame.end());
  }
  HdlcDecoder wireDecoder;
  CHECK_EQ(wireDecoder.decode(concatenated).size(),
           wireAToB.size() + wireBToA.size());
  CHECK_EQ(wireDecoder.stats().fcsErrors, 0U);

  // The second B->A frame is B's Ack to A's first request and was encoded
  // using the negotiated ACCM 0x000A0000; the 0x03 control octet stays raw.
  CHECK(wireBToA.size() >= 2U);
  CHECK(wireBToA[1].size() > 2 && wireBToA[1][2] == 0x03);

  a.sendEchoRequest(0x01020304u, ByteVector{0xDE, 0xAD, 0xBE, 0xEF});
  pumpOnce();
  CHECK_EQ(b.machine().stats().echo_replies_sent, 1U);
  CHECK_EQ(a.machine().stats().echo_replies_received, 1U);

  a.close();
  pumpOnce();
  CHECK_EQ(a.state(), LcpState::Closed);
  CHECK_EQ(b.state(), LcpState::Stopping);
  CHECK_EQ(a.machine().stats().terminate_requests_sent, 1U);
  CHECK_EQ(b.machine().stats().terminate_acks_sent, 1U);

  b.close();
  pumpOnce();
  pumpOnce();
  CHECK_EQ(b.state(), LcpState::Closed);
  CHECK_EQ(a.state(), LcpState::Closed);
  CHECK_EQ(b.machine().stats().terminate_requests_sent, 1U);
  CHECK_EQ(a.machine().stats().terminate_acks_sent, 1U);
}

void testAllStateNamesExist() {
  LcpMachine machine(makeTestConfig(0x0F0F0F0Fu), LcpMachineConfig{});
  CHECK_EQ(machine.state(), LcpState::Initial);
  machine.open();
  CHECK_EQ(machine.state(), LcpState::Starting);
  machine.lowerUp();
  CHECK_EQ(machine.state(), LcpState::ReqSent);
  machine.drainOutgoing();

  CHECK_EQ(std::string(lcpStateName(LcpState::Initial)), "Initial");
  CHECK_EQ(std::string(lcpStateName(LcpState::Starting)), "Starting");
  CHECK_EQ(std::string(lcpStateName(LcpState::Closed)), "Closed");
  CHECK_EQ(std::string(lcpStateName(LcpState::Stopped)), "Stopped");
  CHECK_EQ(std::string(lcpStateName(LcpState::Closing)), "Closing");
  CHECK_EQ(std::string(lcpStateName(LcpState::Stopping)), "Stopping");
  CHECK_EQ(std::string(lcpStateName(LcpState::ReqSent)), "Req-Sent");
  CHECK_EQ(std::string(lcpStateName(LcpState::AckRcvd)), "Ack-Rcvd");
  CHECK_EQ(std::string(lcpStateName(LcpState::AckSent)), "Ack-Sent");
  CHECK_EQ(std::string(lcpStateName(LcpState::Opened)), "Opened");
}

}  // namespace

int main() {
  testFcsAndHdlcFraming();
  testLcpPacketAndOptions();
  testAuthenticationNegotiation();
  testConcurrentPairConverges();
  testStaleIdentifierIsolation();
  testNakLimitConvertsToReject();
  testReceivedNakChangesIdentifier();
  testRestartTimerRetransmissionAndFailure();
  testEndpointRejectAndMalformedOptions();
  testRawLoopbackIsDetectedAndTerminates();
  testRawPairEchoAndTermination();
  testAllStateNamesExist();

  std::cout << "PPP LCP checks: " << g_checks << ", failures: " << g_failures
            << '\n';
  return g_failures == 0 ? 0 : 1;
}
