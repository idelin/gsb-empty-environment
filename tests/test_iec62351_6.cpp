#include "iec62351_6/ber.hpp"
#include "iec62351_6/crypto.hpp"
#include "iec62351_6/guard.hpp"

#include <array>
#include <cstdint>
#include <algorithm>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

using namespace iec62351_6;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

#define CHECK(condition)                                                                          \
  do {                                                                                          \
    ++g_check_count;                                                                            \
    if (!(condition)) {                                                                         \
      ++g_failure_count;                                                                        \
      std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__ << ": " #condition << '\n'; \
    }                                                                                           \
  } while (0)

#define CHECK_EQ(actual, expected) CHECK((actual) == (expected))

#define REQUIRE(condition)                                                                       \
  do {                                                                                          \
    if (!(condition)) {                                                                         \
      ++g_check_count;                                                                        \
      ++g_failure_count;                                                                        \
      std::cerr << "REQUIRE failed at " << __FILE__ << ':' << __LINE__ << ": " #condition << '\n'; \
      return;                                                                                   \
    }                                                                                           \
  } while (0)

std::vector<uint8_t> hexBytes(const std::string& hex) {
  std::vector<uint8_t> result;
  result.reserve(hex.size() / 2);
  for (size_t i = 0; i < hex.size(); i += 2) {
    const auto nibble = [](char character) -> uint8_t {
      if (character >= '0' && character <= '9') return static_cast<uint8_t>(character - '0');
      if (character >= 'a' && character <= 'f')
        return static_cast<uint8_t>(character - 'a' + 10);
      return static_cast<uint8_t>(character - 'A' + 10);
    };
    result.push_back(static_cast<uint8_t>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
  }
  return result;
}

std::string toHex(const uint8_t* data, size_t size) {
  static constexpr char kHexDigits[] = "0123456789abcdef";
  std::string result;
  result.resize(size * 2);
  for (size_t i = 0; i < size; ++i) {
    result[2 * i] = kHexDigits[data[i] >> 4];
    result[2 * i + 1] = kHexDigits[data[i] & 0x0F];
  }
  return result;
}

template <size_t Size>
std::string toHex(const std::array<uint8_t, Size>& value) {
  return toHex(value.data(), value.size());
}

const std::vector<uint8_t> kHmacKey =
    hexBytes("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
const std::array<uint8_t, 16> kAesKey = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
    0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F};
const std::array<uint8_t, 12> kIv = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15,
                                      0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B};

constexpr uint16_t kAppId = 0x0042;
constexpr uint32_t kBaseTimeSeconds = 1'700'000'000u;
constexpr uint64_t kBaseTimeMs = static_cast<uint64_t>(kBaseTimeSeconds) * 1000ULL;
constexpr uint32_t kHmacKeyId = 0x01020304u;
constexpr uint32_t kAesKeyId = 0x05060708u;
const std::string kGooseRef = "PROT/TEST_IED/LLN0$GO$TRIP";
const std::string kSvId = "PROT/TEST_IED/LLN0$SV$SMP";
const std::string kSv4800Id = "PROT/TEST_IED/LLN0$SV$SMP48";
const std::string kRotationRef = "PROT/ROT_IED/LLN0$GO$KEY";

std::array<uint8_t, 4> keyIdBytes(uint32_t key_id) {
  return {static_cast<uint8_t>((key_id >> 24) & 0xFFu),
          static_cast<uint8_t>((key_id >> 16) & 0xFFu),
          static_cast<uint8_t>((key_id >> 8) & 0xFFu),
          static_cast<uint8_t>(key_id & 0xFFu)};
}

ExtendedSecurityInfo makeSecurity(Algorithm algorithm, uint32_t key_id = kHmacKeyId,
                                  uint32_t time_of_current_key = kBaseTimeSeconds,
                                  uint16_t time_to_next_key_minutes = 60) {
  ExtendedSecurityInfo security;
  security.version = 1;
  security.time_of_current_key = time_of_current_key;
  security.time_to_next_key_minutes = time_to_next_key_minutes;
  security.algorithm = algorithm;
  security.key_id = keyIdBytes(key_id);
  security.initialization_vector = kIv;
  return security;
}

KeyMaterial keyMaterialFor(Algorithm algorithm) {
  if (isGmacAlgorithm(algorithm)) {
    return KeyMaterial{std::vector<uint8_t>(kAesKey.begin(), kAesKey.end())};
  }
  return KeyMaterial{kHmacKey};
}

SecurityPolicy makePolicy(Algorithm algorithm, uint64_t grace_seconds = 0) {
  SecurityPolicy policy;
  policy.required_algorithm = algorithm;
  policy.key_grace_seconds = grace_seconds;
  return policy;
}

KeyRegistry makeRegistry(Algorithm algorithm, uint32_t key_id) {
  KeyRegistry registry;
  registry.addKey(key_id, keyMaterialFor(algorithm).secret);
  return registry;
}

GooseFields makeGoose(uint32_t st_num = 1, uint32_t sq_num = 0, bool simulation = false,
                      uint32_t ttl_ms = 60000, uint32_t event_time = kBaseTimeSeconds,
                      uint32_t conf_rev = 1, const std::string& gocb_ref = kGooseRef) {
  GooseFields goose;
  goose.gocb_ref = gocb_ref;
  goose.time_allowed_to_live_ms = ttl_ms;
  goose.st_num = st_num;
  goose.sq_num = sq_num;
  goose.simulation = simulation;
  goose.conf_rev = conf_rev;
  goose.has_conf_rev = true;
  goose.event_time_seconds = event_time;
  goose.has_event_time = true;
  return goose;
}

SvFields makeSv(uint32_t smp_cnt = 0, uint32_t conf_rev = 1,
                const std::string& sv_id = kSvId) {
  SvFields sv;
  sv.sv_id = sv_id;
  sv.smp_cnt = smp_cnt;
  sv.conf_rev = conf_rev;
  sv.has_conf_rev = true;
  return sv;
}

void expectAccepted(SecureFrameGateway& gateway, const std::vector<uint8_t>& frame,
                    uint64_t now_ms = kBaseTimeMs) {
  const VerifyResult result = gateway.verify(frame, now_ms);
  CHECK(result.accepted);
  if (!result.accepted) {
    std::cerr << "  expected acceptance, got " << rejectReasonName(result.reason) << ": "
              << result.message << '\n';
  }
}

void expectRejected(SecureFrameGateway& gateway, const std::vector<uint8_t>& frame,
                    RejectReason expected_reason, uint64_t now_ms = kBaseTimeMs) {
  const VerifyResult result = gateway.verify(frame, now_ms);
  CHECK(!result.accepted);
  CHECK_EQ(result.reason, expected_reason);
  if (result.reason != expected_reason) {
    std::cerr << "  expected " << rejectReasonName(expected_reason) << ", got "
              << rejectReasonName(result.reason) << ": " << result.message << '\n';
  }
}

void testCryptoPrimitives() {
  const uint8_t empty[1] = {0};
  CHECK_EQ(toHex(crypto::sha256(empty, 0)),
           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  CHECK_EQ(toHex(crypto::sha256(reinterpret_cast<const uint8_t*>("abc"), 3)),
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  const std::vector<uint8_t> hmac_key = hexBytes("4A656665");  // "Jefe"
  const std::string hmac_message = "what do ya want for nothing?";
  CHECK_EQ(toHex(crypto::hmacSha256(hmac_key,
                                   reinterpret_cast<const uint8_t*>(hmac_message.data()),
                                   hmac_message.size())),
           "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");

  const std::array<uint8_t, 16> aes_plain = {
      0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
      0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
  CHECK_EQ(toHex(crypto::aes128EncryptBlock(kAesKey, aes_plain)),
           "69c4e0d86a7b0430d8cdb78070b4c55a");

  CHECK_EQ(toHex(crypto::aesGmac128(kAesKey, kIv.data(), kIv.size(), nullptr, 0)),
           "0ed7259add1011e159d00e61b1925410");

  const std::vector<uint8_t> aad_15 = hexBytes("49454336323335312d362d474d4143");
  CHECK_EQ(toHex(crypto::aesGmac128(kAesKey, kIv.data(), kIv.size(), aad_15.data(),
                                    aad_15.size())),
           "c8a6b63a217a7b0d983d07b8c302d591");

  const std::vector<uint8_t> aad_16 = hexBytes("000102030405060708090a0b0c0d0e0f");
  CHECK_EQ(toHex(crypto::aesGmac128(kAesKey, kIv.data(), kIv.size(), aad_16.data(),
                                    aad_16.size())),
           "308e30b847426fcd1f26224c34584e84");

  const std::vector<uint8_t> aad_32 =
      hexBytes("000102030405060708090a0b0c0d0e0f000102030405060708090a0b0c0d0e0f");
  CHECK_EQ(toHex(crypto::aesGmac128(kAesKey, kIv.data(), kIv.size(), aad_32.data(),
                                    aad_32.size())),
           "8ff0ecab16bd822a69a4c1b645992772");

  const uint8_t left[4] = {1, 2, 3, 4};
  const uint8_t right[4] = {1, 2, 3, 4};
  const uint8_t wrong[4] = {1, 2, 3, 5};
  CHECK(crypto::constantTimeEqual(left, right, 4));
  CHECK(!crypto::constantTimeEqual(left, wrong, 4));
}

void testBerStrictLengthEncoding() {
  const std::vector<uint8_t> leading_zero_long = {
      0x30, 0x82, 0x00, 0x05, 0x01, 0x02, 0x03, 0x04, 0x05};
  ber::Reader leading_reader(leading_zero_long);
  bool threw = false;
  try {
    static_cast<void>(leading_reader.readTlv());
  } catch (const ber::BerError&) {
    threw = true;
  }
  CHECK(threw);

  const std::vector<uint8_t> unnecessary_long_short = {
      0x30, 0x81, 0x05, 0x01, 0x02, 0x03, 0x04, 0x05};
  ber::Reader short_long_reader(unnecessary_long_short);
  threw = false;
  try {
    static_cast<void>(short_long_reader.readTlv());
  } catch (const ber::BerError&) {
    threw = true;
  }
  CHECK(threw);

  const std::vector<uint8_t> indefinite = {0x30, 0x80};
  ber::Reader indefinite_reader(indefinite);
  threw = false;
  try {
    static_cast<void>(indefinite_reader.readTlv());
  } catch (const ber::BerError&) {
    threw = true;
  }
  CHECK(threw);

  const std::vector<uint8_t> out_of_bounds = {0x30, 0x05, 0x01, 0x02};
  ber::Reader bounds_reader(out_of_bounds);
  threw = false;
  try {
    static_cast<void>(bounds_reader.readTlv());
  } catch (const ber::BerError&) {
    threw = true;
  }
  CHECK(threw);

  const std::vector<uint8_t> encoded = ber::encodeTlv(0x30, ber::encodeInteger(123456));
  ber::Reader roundtrip_reader(encoded);
  const ber::Tlv tlv = roundtrip_reader.readTlv();
  CHECK_EQ(tlv.tag, 0x30);
  CHECK_EQ(tlv.total_size, encoded.size());
  CHECK_EQ(tlv.length, ber::encodeInteger(123456).size());
}

void testGooseParsingAndEveryAlgorithm() {
  const Algorithm algorithms[] = {Algorithm::HmacSha256_80, Algorithm::HmacSha256_128,
                                   Algorithm::HmacSha256_256, Algorithm::AesGmac_64,
                                   Algorithm::AesGmac_128};

  for (Algorithm algorithm : algorithms) {
    const uint32_t key_id = isGmacAlgorithm(algorithm) ? kAesKeyId : kHmacKeyId;
    const ExtendedSecurityInfo security = makeSecurity(algorithm, key_id);
    const std::vector<uint8_t> frame =
        buildGooseFrame(kAppId, 7, makeGoose(1, 0, false, 4000, kBaseTimeSeconds, 1),
                        security, keyMaterialFor(algorithm));

    const ParseResult parsed = parseFrame(frame);
    REQUIRE(parsed.ok);
    const Frame& parsed_frame = parsed.frame;
    CHECK_EQ(parsed_frame.app_id, kAppId);
    CHECK_EQ(parsed_frame.reserved2, static_cast<uint16_t>(kSecurityInfoFlag | 7));
    CHECK(parsed_frame.security_info_flag);
    CHECK_EQ(parsed_frame.key_version, 7);
    CHECK_EQ(parsed_frame.reserved1, static_cast<uint16_t>(parsed_frame.extended_pdu.size()));
    CHECK_EQ(parsed_frame.length, parsed_frame.signed_length);
    CHECK_EQ(parsed_frame.signed_length, frame.size() - parsed_frame.mac_tag.size());
    CHECK_EQ(parsed_frame.security.algorithm, algorithm);
    CHECK_EQ(parsed_frame.security.key_id, keyIdBytes(key_id));
    CHECK_EQ(parsed_frame.security.initialization_vector, kIv);
    CHECK_EQ(parsed_frame.mac_tag.size(), macTagLength(algorithm));
    CHECK_EQ(parsed_frame.kind, FrameKind::Goose);
    CHECK_EQ(parsed_frame.goose.gocb_ref, kGooseRef);
    CHECK_EQ(parsed_frame.goose.time_allowed_to_live_ms, 4000u);
    CHECK_EQ(parsed_frame.goose.st_num, 1u);
    CHECK_EQ(parsed_frame.goose.sq_num, 0u);
    CHECK(!parsed_frame.goose.simulation);
    CHECK_EQ(parsed_frame.goose.conf_rev, 1u);
    CHECK_EQ(parsed_frame.goose.event_time_seconds, kBaseTimeSeconds);

    KeyRegistry registry = makeRegistry(algorithm, key_id);
    SecureFrameGateway gateway(makePolicy(algorithm, 60), std::move(registry));
    expectAccepted(gateway, frame, kBaseTimeMs);

    const auto states = gateway.gooseStatesSnapshot();
    REQUIRE(states.size() == 1);
    CHECK_EQ(states.begin()->second.last_st_num, 1u);
    CHECK_EQ(states.begin()->second.last_sq_num, 0u);
    CHECK_EQ(states.begin()->second.last_key_id, key_id);
  }
}

void testSvAuthenticationWrapAndModulus() {
  KeyRegistry registry = makeRegistry(Algorithm::HmacSha256_256, kHmacKeyId);
  SecureFrameGateway gateway(makePolicy(Algorithm::HmacSha256_256, 60), std::move(registry));
  const ExtendedSecurityInfo security = makeSecurity(Algorithm::HmacSha256_256);

  const std::vector<uint8_t> sv_zero =
      buildSvFrame(kAppId, 1, makeSv(0), security, kHmacKey);
  const ParseResult parsed = parseFrame(sv_zero);
  REQUIRE(parsed.ok);
  CHECK_EQ(parsed.frame.kind, FrameKind::Sv);
  CHECK_EQ(parsed.frame.sv.sv_id, kSvId);
  CHECK_EQ(parsed.frame.sv.smp_cnt, 0u);
  CHECK_EQ(parsed.frame.sv.conf_rev, 1u);
  expectAccepted(gateway, sv_zero);

  expectAccepted(gateway, buildSvFrame(kAppId, 1, makeSv(1), security, kHmacKey));
  expectAccepted(gateway, buildSvFrame(kAppId, 1, makeSv(2), security, kHmacKey));
  expectRejected(gateway, buildSvFrame(kAppId, 1, makeSv(1), security, kHmacKey),
                 RejectReason::SvSequenceReplay);

  for (uint32_t count = 3; count <= 10; ++count) {
    expectAccepted(gateway, buildSvFrame(kAppId, 1, makeSv(count), security, kHmacKey));
  }
  expectRejected(gateway, buildSvFrame(kAppId, 1, makeSv(9), security, kHmacKey),
                 RejectReason::SvSequenceReplay);
  expectRejected(gateway, buildSvFrame(kAppId, 1, makeSv(4000), security, kHmacKey),
                 RejectReason::SvCountOutOfRange);

  KeyRegistry wrap_registry = makeRegistry(Algorithm::HmacSha256_256, kHmacKeyId);
  SecureFrameGateway wrap_gateway(makePolicy(Algorithm::HmacSha256_256, 60),
                                  std::move(wrap_registry));
  expectAccepted(wrap_gateway,
                 buildSvFrame(kAppId, 1, makeSv(3998), security, kHmacKey));
  expectAccepted(wrap_gateway,
                 buildSvFrame(kAppId, 1, makeSv(3999), security, kHmacKey));
  expectAccepted(wrap_gateway,
                 buildSvFrame(kAppId, 1, makeSv(0), security, kHmacKey));
  expectAccepted(wrap_gateway,
                 buildSvFrame(kAppId, 1, makeSv(1), security, kHmacKey));
  expectRejected(wrap_gateway,
                 buildSvFrame(kAppId, 1, makeSv(0), security, kHmacKey),
                 RejectReason::SvSequenceReplay);
  expectRejected(wrap_gateway,
                 buildSvFrame(kAppId, 1, makeSv(3999), security, kHmacKey),
                 RejectReason::SvSequenceReplay);
  expectRejected(wrap_gateway,
                 buildSvFrame(kAppId, 1, makeSv(1), security, kHmacKey),
                 RejectReason::SvSequenceReplay);

  gateway.setSvCycleModulus(kAppId, kSv4800Id, 4800);
  expectAccepted(gateway,
                 buildSvFrame(kAppId, 1, makeSv(4798, 1, kSv4800Id), security, kHmacKey));
  expectAccepted(gateway,
                 buildSvFrame(kAppId, 1, makeSv(4799, 1, kSv4800Id), security, kHmacKey));
  expectAccepted(gateway,
                 buildSvFrame(kAppId, 1, makeSv(0, 1, kSv4800Id), security, kHmacKey));
  expectRejected(gateway,
                 buildSvFrame(kAppId, 1, makeSv(4800, 1, kSv4800Id), security, kHmacKey),
                 RejectReason::SvCountOutOfRange);
  expectRejected(gateway,
                 buildSvFrame(kAppId, 1, makeSv(4799, 1, kSv4800Id), security, kHmacKey),
                 RejectReason::SvSequenceReplay);

  KeyRegistry aes_registry = makeRegistry(Algorithm::AesGmac_128, kAesKeyId);
  SecureFrameGateway aes_gateway(makePolicy(Algorithm::AesGmac_128, 60),
                                std::move(aes_registry));
  const ExtendedSecurityInfo aes_security = makeSecurity(Algorithm::AesGmac_128, kAesKeyId);
  const std::vector<uint8_t> aes_sv =
      buildSvFrame(kAppId, 1, makeSv(123), aes_security, keyMaterialFor(Algorithm::AesGmac_128));
  expectAccepted(aes_gateway, aes_sv);
}

void testAlgorithmDowngradeAndAuthenticationTampering() {
  KeyRegistry registry = makeRegistry(Algorithm::HmacSha256_256, kHmacKeyId);
  SecureFrameGateway gateway(makePolicy(Algorithm::HmacSha256_256, 60), std::move(registry));
  const ExtendedSecurityInfo strong_security =
      makeSecurity(Algorithm::HmacSha256_256);
  const std::vector<uint8_t> strong_frame =
      buildGooseFrame(kAppId, 1, makeGoose(1, 0), strong_security, kHmacKey);
  expectAccepted(gateway, strong_frame);

  const Algorithm weaker_algorithms[] = {
      Algorithm::None, Algorithm::HmacSha256_80, Algorithm::HmacSha256_128,
      Algorithm::AesGmac_64, Algorithm::AesGmac_128};
  for (Algorithm algorithm : weaker_algorithms) {
    const uint32_t key_id = isGmacAlgorithm(algorithm) ? kAesKeyId : kHmacKeyId;
    const ExtendedSecurityInfo security = makeSecurity(algorithm, key_id);
    const std::vector<uint8_t> frame =
        buildGooseFrame(kAppId, 1, makeGoose(1, 0), security, keyMaterialFor(algorithm));
    expectRejected(gateway, frame, RejectReason::AlgorithmDowngrade);
  }

  KeyRegistry aes_registry = makeRegistry(Algorithm::AesGmac_128, kAesKeyId);
  SecureFrameGateway aes_gateway(makePolicy(Algorithm::AesGmac_128, 60),
                                 std::move(aes_registry));
  const Algorithm aes_weak[] = {Algorithm::None, Algorithm::HmacSha256_256,
                                Algorithm::AesGmac_64};
  for (Algorithm algorithm : aes_weak) {
    const uint32_t key_id = isGmacAlgorithm(algorithm) ? kAesKeyId : kHmacKeyId;
    const ExtendedSecurityInfo security = makeSecurity(algorithm, key_id);
    const std::vector<uint8_t> frame =
        buildGooseFrame(kAppId, 1, makeGoose(1, 0), security, keyMaterialFor(algorithm));
    expectRejected(aes_gateway, frame, RejectReason::AlgorithmDowngrade);
  }

  std::vector<uint8_t> truncated_tag = strong_frame;
  truncated_tag.resize(strong_frame.size() - 24);
  const ParseResult truncated_parse = parseFrame(truncated_tag);
  CHECK(!truncated_parse.ok);
  CHECK_EQ(truncated_parse.error, ParseErrorCode::MacTagLength);
  expectRejected(gateway, truncated_tag, RejectReason::ParseError);

  std::vector<uint8_t> appended = strong_frame;
  appended.push_back(0x00);
  const ParseResult appended_parse = parseFrame(appended);
  CHECK(!appended_parse.ok);
  CHECK_EQ(appended_parse.error, ParseErrorCode::MacTagLength);

  std::vector<uint8_t> header_tampered = strong_frame;
  header_tampered[7] ^= 0x01;
  expectRejected(gateway, header_tampered, RejectReason::AuthenticationFailed);

  std::vector<uint8_t> tag_tampered = strong_frame;
  tag_tampered.back() ^= 0x01;
  expectRejected(gateway, tag_tampered, RejectReason::AuthenticationFailed);

  std::vector<uint8_t> payload_tampered = strong_frame;
  const std::string reference = kGooseRef;
  auto position = std::search(payload_tampered.begin(), payload_tampered.end(),
                             reference.begin(), reference.end());
  REQUIRE(position != payload_tampered.end());
  (*position) ^= 0xFF;
  expectRejected(gateway, payload_tampered, RejectReason::AuthenticationFailed);

  const std::vector<uint8_t> wrong_key_secret(32, 0x77);
  const std::vector<uint8_t> wrong_key_frame =
      buildGooseFrame(kAppId, 1, makeGoose(1, 0), strong_security, wrong_key_secret);
  expectRejected(gateway, wrong_key_frame, RejectReason::AuthenticationFailed);
}

void testGooseSequenceReplayAndTtlWindow() {
  KeyRegistry registry = makeRegistry(Algorithm::HmacSha256_256, kHmacKeyId);
  SecureFrameGateway gateway(makePolicy(Algorithm::HmacSha256_256, 120), std::move(registry));
  const ExtendedSecurityInfo security = makeSecurity(Algorithm::HmacSha256_256);

  const std::vector<uint8_t> first =
      buildGooseFrame(kAppId, 1, makeGoose(1, 0), security, kHmacKey);
  expectAccepted(gateway, first, kBaseTimeMs);
  expectRejected(gateway, first, RejectReason::GooseSequenceRepeat, kBaseTimeMs);

  const std::vector<uint8_t> retransmission =
      buildGooseFrame(kAppId, 1, makeGoose(1, 1), security, kHmacKey);
  expectAccepted(gateway, retransmission, kBaseTimeMs + 1000);
  expectRejected(gateway, retransmission, RejectReason::GooseSequenceRepeat,
                 kBaseTimeMs + 1000);

  const std::vector<uint8_t> rollback =
      buildGooseFrame(kAppId, 1, makeGoose(0, 0), security, kHmacKey);
  expectRejected(gateway, rollback, RejectReason::GooseStateRollback, kBaseTimeMs + 2000);

  const std::vector<uint8_t> advance_with_bad_sq =
      buildGooseFrame(kAppId, 1, makeGoose(3, 1), security, kHmacKey);
  expectRejected(gateway, advance_with_bad_sq,
                 RejectReason::GooseSequenceResetRequired, kBaseTimeMs + 3000);

  const std::vector<uint8_t> state_two =
      buildGooseFrame(kAppId, 1, makeGoose(2, 0), security, kHmacKey);
  expectAccepted(gateway, state_two, kBaseTimeMs + 4000);
  expectRejected(gateway, state_two, RejectReason::GooseSequenceRepeat,
                 kBaseTimeMs + 4000);

  const std::vector<uint8_t> state_three =
      buildGooseFrame(kAppId, 1, makeGoose(3, 0), security, kHmacKey);
  expectAccepted(gateway, state_three, kBaseTimeMs + 5000);
  expectRejected(gateway, first, RejectReason::GooseStateRollback, kBaseTimeMs + 6000);

  KeyRegistry ttl_registry = makeRegistry(Algorithm::HmacSha256_256, kHmacKeyId);
  SecureFrameGateway ttl_gateway(makePolicy(Algorithm::HmacSha256_256, 0),
                                 std::move(ttl_registry));
  const ExtendedSecurityInfo ttl_security =
      makeSecurity(Algorithm::HmacSha256_256, kHmacKeyId, kBaseTimeSeconds, 60);
  const std::vector<uint8_t> ttl_frame = buildGooseFrame(
      kAppId, 1, makeGoose(1, 0, false, 1000, kBaseTimeSeconds, 1), ttl_security, kHmacKey);
  expectAccepted(ttl_gateway, ttl_frame, kBaseTimeMs + 1000);

  KeyRegistry stale_registry = makeRegistry(Algorithm::HmacSha256_256, kHmacKeyId);
  SecureFrameGateway stale_gateway(makePolicy(Algorithm::HmacSha256_256, 0),
                                   std::move(stale_registry));
  expectRejected(stale_gateway, ttl_frame, RejectReason::StaleTtl, kBaseTimeMs + 1001);
}

void testSimulationAuthorization() {
  KeyRegistry registry = makeRegistry(Algorithm::HmacSha256_256, kHmacKeyId);
  SecureFrameGateway gateway(makePolicy(Algorithm::HmacSha256_256, 60), std::move(registry));
  const ExtendedSecurityInfo security = makeSecurity(Algorithm::HmacSha256_256);

  const std::vector<uint8_t> simulation_frame =
      buildGooseFrame(kAppId, 1, makeGoose(1, 0, true), security, kHmacKey);
  expectRejected(gateway, simulation_frame, RejectReason::SimulationForbidden);

  const std::vector<uint8_t> normal_frame =
      buildGooseFrame(kAppId, 1, makeGoose(1, 0, false), security, kHmacKey);
  expectAccepted(gateway, normal_frame);
  expectRejected(gateway, simulation_frame, RejectReason::SimulationForbidden);

  gateway.authorizeSimulationChannel(kAppId, kGooseRef);
  const std::vector<uint8_t> authorized_simulation =
      buildGooseFrame(kAppId, 1, makeGoose(2, 0, true), security, kHmacKey);
  expectAccepted(gateway, authorized_simulation);

  const std::vector<uint8_t> other_channel_simulation = buildGooseFrame(
      kAppId, 1, makeGoose(1, 0, true, 4000, kBaseTimeSeconds, 1, "PROT/OTHER$GO$TEST"),
      security, kHmacKey);
  expectRejected(gateway, other_channel_simulation, RejectReason::SimulationForbidden);

  SecurityPolicy open_policy = makePolicy(Algorithm::HmacSha256_256, 60);
  open_policy.allow_simulation = true;
  KeyRegistry open_registry = makeRegistry(Algorithm::HmacSha256_256, kHmacKeyId);
  SecureFrameGateway open_gateway(open_policy, std::move(open_registry));
  expectAccepted(open_gateway, simulation_frame);
}

void testLengthCouplingAndMalformedFrames() {
  const ExtendedSecurityInfo security = makeSecurity(Algorithm::HmacSha256_256);
  const std::vector<uint8_t> valid =
      buildGooseFrame(kAppId, 1, makeGoose(1, 0), security, kHmacKey);
  const ParseResult valid_parse = parseFrame(valid);
  REQUIRE(valid_parse.ok);
  CHECK_EQ(valid_parse.frame.reserved1, valid_parse.frame.extended_pdu.size());

  std::vector<uint8_t> reserved1_mismatch = valid;
  reserved1_mismatch[5] = static_cast<uint8_t>(reserved1_mismatch[5] + 1);
  const ParseResult reserved_result = parseFrame(reserved1_mismatch);
  CHECK(!reserved_result.ok);
  CHECK_EQ(reserved_result.error, ParseErrorCode::ExtendedLengthMismatch);

  std::vector<uint8_t> outer_length_mismatch = valid;
  outer_length_mismatch[3] = static_cast<uint8_t>(outer_length_mismatch[3] + 1);
  const ParseResult length_result = parseFrame(outer_length_mismatch);
  CHECK(!length_result.ok);
  CHECK_EQ(length_result.error, ParseErrorCode::OuterLengthMismatch);

  std::vector<uint8_t> bad_extension_length = valid;
  bad_extension_length[9] = 0x7F;
  const ParseResult extension_length_result = parseFrame(bad_extension_length);
  CHECK(!extension_length_result.ok);
  CHECK_EQ(extension_length_result.error, ParseErrorCode::BerEncoding);

  std::vector<uint8_t> unknown_algorithm = valid;
  const std::vector<uint8_t> algorithm_tlv = {
      0x83, 0x01, static_cast<uint8_t>(Algorithm::HmacSha256_256)};
  auto algorithm_position = std::search(unknown_algorithm.begin(), unknown_algorithm.end(),
                                       algorithm_tlv.begin(), algorithm_tlv.end());
  REQUIRE(algorithm_position != unknown_algorithm.end());
  *(algorithm_position + 2) = 0x09;
  const ParseResult unknown_algorithm_result = parseFrame(unknown_algorithm);
  CHECK(!unknown_algorithm_result.ok);
  CHECK_EQ(unknown_algorithm_result.error, ParseErrorCode::UnknownAlgorithm);

  std::vector<uint8_t> truncated = valid;
  truncated.resize(30);
  const ParseResult truncated_result = parseFrame(truncated);
  CHECK(!truncated_result.ok);

  std::vector<uint8_t> header_only(7, 0);
  const ParseResult header_result = parseFrame(header_only);
  CHECK(!header_result.ok);
  CHECK_EQ(header_result.error, ParseErrorCode::TruncatedHeader);
}

void testKeyRotationBoundaryAndSharedSequenceState() {
  constexpr uint32_t kOldKeyId = 0xAAAAAAAAu;
  constexpr uint32_t kNewKeyId = 0xBBBBBBBBu;
  constexpr uint32_t kRotationStart = 1000u;
  constexpr uint64_t kRotationNow = static_cast<uint64_t>(kRotationStart) * 1000ULL;

  KeyRegistry shared_registry;
  shared_registry.addKey(kOldKeyId, kHmacKey);
  shared_registry.addKey(kNewKeyId, kHmacKey);
  SecureFrameGateway shared_gateway(makePolicy(Algorithm::HmacSha256_256, 60),
                                    std::move(shared_registry));
  const ExtendedSecurityInfo old_security =
      makeSecurity(Algorithm::HmacSha256_256, kOldKeyId, kRotationStart, 60);
  const ExtendedSecurityInfo new_security =
      makeSecurity(Algorithm::HmacSha256_256, kNewKeyId, kRotationStart, 60);

  const std::vector<uint8_t> old_st1_sq0 = buildGooseFrame(
      kAppId, 1, makeGoose(1, 0, false, 100'000'000u, kRotationStart, 1, kRotationRef),
      old_security, kHmacKey);
  expectAccepted(shared_gateway, old_st1_sq0, kRotationNow);

  const std::vector<uint8_t> new_st1_sq1 = buildGooseFrame(
      kAppId, 1, makeGoose(1, 1, false, 100'000'000u, kRotationStart, 1, kRotationRef),
      new_security, kHmacKey);
  expectAccepted(shared_gateway, new_st1_sq1, kRotationNow + 1000);

  expectRejected(shared_gateway, old_st1_sq0, RejectReason::GooseSequenceRepeat,
                 kRotationNow + 2000);
  expectRejected(shared_gateway, new_st1_sq1, RejectReason::GooseSequenceRepeat,
                 kRotationNow + 3000);

  const std::vector<uint8_t> old_st2_sq0 = buildGooseFrame(
      kAppId, 1, makeGoose(2, 0, false, 100'000'000u, kRotationStart, 1, kRotationRef),
      old_security, kHmacKey);
  expectAccepted(shared_gateway, old_st2_sq0, kRotationNow + 4000);

  const std::vector<uint8_t> new_st2_sq0 = buildGooseFrame(
      kAppId, 1, makeGoose(2, 0, false, 100'000'000u, kRotationStart, 1, kRotationRef),
      new_security, kHmacKey);
  expectRejected(shared_gateway, new_st2_sq0, RejectReason::GooseSequenceRepeat,
                 kRotationNow + 5000);

  KeyRegistry boundary_registry;
  boundary_registry.addKey(kOldKeyId, kHmacKey);
  SecureFrameGateway boundary_gateway(makePolicy(Algorithm::HmacSha256_256, 30),
                                      std::move(boundary_registry));
  const ExtendedSecurityInfo boundary_old_security =
      makeSecurity(Algorithm::HmacSha256_256, kOldKeyId, kRotationStart, 1);

  const std::vector<uint8_t> boundary_sq0 = buildGooseFrame(
      kAppId, 1, makeGoose(1, 0, false, 100'000'000u, kRotationStart, 1, kRotationRef),
      boundary_old_security, kHmacKey);
  expectAccepted(boundary_gateway, boundary_sq0, 1'059'000ULL);

  const std::vector<uint8_t> boundary_sq1 = buildGooseFrame(
      kAppId, 1, makeGoose(1, 1, false, 100'000'000u, kRotationStart, 1, kRotationRef),
      boundary_old_security, kHmacKey);
  expectAccepted(boundary_gateway, boundary_sq1, 1'060'000ULL);

  const std::vector<uint8_t> boundary_sq2 = buildGooseFrame(
      kAppId, 1, makeGoose(1, 2, false, 100'000'000u, kRotationStart, 1, kRotationRef),
      boundary_old_security, kHmacKey);
  expectAccepted(boundary_gateway, boundary_sq2, 1'089'000ULL);

  const std::vector<uint8_t> expired_sq3 = buildGooseFrame(
      kAppId, 1, makeGoose(1, 3, false, 100'000'000u, kRotationStart, 1, kRotationRef),
      boundary_old_security, kHmacKey);
  expectRejected(boundary_gateway, expired_sq3, RejectReason::KeyExpired, 1'090'000ULL);

  boundary_gateway.keys().addKey(kNewKeyId, kHmacKey);
  const ExtendedSecurityInfo boundary_new_security =
      makeSecurity(Algorithm::HmacSha256_256, kNewKeyId, 1060, 60);
  const std::vector<uint8_t> rotated_sq3 = buildGooseFrame(
      kAppId, 1, makeGoose(1, 3, false, 100'000'000u, 1060, 1, kRotationRef),
      boundary_new_security, kHmacKey);
  expectAccepted(boundary_gateway, rotated_sq3, 1'090'000ULL);

  KeyRegistry future_registry;
  future_registry.addKey(kOldKeyId, kHmacKey);
  SecureFrameGateway future_gateway(makePolicy(Algorithm::HmacSha256_256, 0),
                                    std::move(future_registry));
  const ExtendedSecurityInfo future_security =
      makeSecurity(Algorithm::HmacSha256_256, kOldKeyId, 2000, 60);
  const std::vector<uint8_t> future_frame = buildGooseFrame(
      kAppId, 1, makeGoose(1, 0, false, 100'000'000u, 2000, 1, kRotationRef),
      future_security,
      kHmacKey);
  expectRejected(future_gateway, future_frame, RejectReason::KeyNotYetValid, 1'000'000ULL);

  SecureFrameGateway unknown_key_gateway(makePolicy(Algorithm::HmacSha256_256, 0),
                                         KeyRegistry{});
  const ExtendedSecurityInfo unknown_security =
      makeSecurity(Algorithm::HmacSha256_256, 0x12345678u);
  const std::vector<uint8_t> unknown_key_frame =
      buildGooseFrame(kAppId, 1, makeGoose(1, 0), unknown_security, kHmacKey);
  expectRejected(unknown_key_gateway, unknown_key_frame, RejectReason::UnknownKeyId);
}

}  // namespace

int main() {
  testCryptoPrimitives();
  testBerStrictLengthEncoding();
  testGooseParsingAndEveryAlgorithm();
  testSvAuthenticationWrapAndModulus();
  testAlgorithmDowngradeAndAuthenticationTampering();
  testGooseSequenceReplayAndTtlWindow();
  testSimulationAuthorization();
  testLengthCouplingAndMalformedFrames();
  testKeyRotationBoundaryAndSharedSequenceState();

  std::cout << "IEC 62351-6 test suite: " << g_check_count << " checks, "
            << g_failure_count << " failures\n";
  return g_failure_count == 0 ? 0 : 1;
}
