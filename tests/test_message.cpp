#include "test_framework.hpp"
#include "test_util.hpp"

#include "nas5g/message.hpp"
#include "nas5g/types.hpp"

using namespace nas5g;
using namespace nas5g_test;

NAS_TEST(parses_plain_5gmm_message) {
  ByteVector pdu = buildPlainNasMessage(kMsgRegistrationRequest,
                                       hexBytes("010203"));
  NAS_CHECK_EQ(pdu[0], kEpd5gmm);
  NAS_CHECK_EQ(pdu[1], static_cast<uint8_t>(SecurityHeaderType::Plain));

  ParseOutcome outcome = parseNasMessage(ByteSpan(pdu));
  NAS_CHECK_MSG(outcome.ok, outcome.detail);
  NAS_CHECK(!outcome.message.securityProtected);
  NAS_CHECK_EQ(outcome.message.securityHeaderType, SecurityHeaderType::Plain);
  NAS_CHECK(outcome.message.messageTypeKnown);
  NAS_CHECK_EQ(outcome.message.messageType, kMsgRegistrationRequest);
  NAS_CHECK_EQ(outcome.message.payload.size(), 4u);  // msg type + 3 IE bytes
}

NAS_TEST(parses_protected_header_fields_big_endian) {
  ByteVector pdu = hexBytes(
      "7e01"                  // EPD=0x7E, SHT=1 (integrity protected)
      "01020304"             // MAC
      "00000005"             // NAS COUNT = 5
      "7e005e"               // inner plain Security Mode Complete
      "aabb");

  ParseOutcome outcome = parseNasMessage(ByteSpan(pdu));
  NAS_CHECK_MSG(outcome.ok, outcome.detail);
  const ParsedNasMessage& message = outcome.message;
  NAS_CHECK(message.securityProtected);
  NAS_CHECK_EQ(message.securityHeaderType,
               SecurityHeaderType::IntegrityProtected);
  NAS_CHECK_EQ(message.mac, 0x01020304u);
  NAS_CHECK_EQ(message.nasCount, 5u);
  NAS_CHECK_EQ(message.macField.size(), 4u);
  NAS_CHECK_EQ(message.countField.size(), 4u);
  NAS_CHECK_EQ(message.payload.size(), 5u);
  NAS_CHECK(message.messageTypeKnown);
  NAS_CHECK_EQ(message.messageType, kMsgSecurityModeComplete);
}

NAS_TEST(accepts_all_defined_security_header_types) {
  for (uint8_t type = 0; type <= 4; ++type) {
    ByteVector pdu;
    pdu.push_back(kEpd5gmm);
    pdu.push_back(type);
    if (type == 0) {
      pdu.push_back(kMsgSecurityModeComplete);
    } else if (type == 2 || type == 4) {
      // Ciphered inner payload is opaque, so no inner EPD check.
      pdu.insert(pdu.end(), 4, 0x11);  // MAC
      pdu.insert(pdu.end(), 4, 0x00);  // COUNT
      pdu.insert(pdu.end(), 8, 0xCD); // ciphered inner
    } else {
      pdu.insert(pdu.end(), 4, 0x22);  // MAC
      pdu.insert(pdu.end(), 4, 0x00);  // COUNT
      ByteVector inner = buildPlainNasMessage(kMsgSecurityModeComplete);
      pdu.insert(pdu.end(), inner.begin(), inner.end());
    }
    ParseOutcome outcome = parseNasMessage(ByteSpan(pdu));
    NAS_CHECK_MSG(outcome.ok,
                  std::string("type ") + std::to_string(type) + ": " +
                      outcome.detail);
    NAS_CHECK_EQ(static_cast<uint8_t>(outcome.message.securityHeaderType),
                 type);
  }
}

NAS_TEST(rejects_bad_epd_values) {
  const uint8_t badEpds[] = {0x00, 0x7A, 0x7F, 0xFF};
  for (uint8_t epd : badEpds) {
    ByteVector pdu = {epd, 0x00, kMsgRegistrationRequest};
    ParseOutcome outcome = parseNasMessage(ByteSpan(pdu));
    NAS_CHECK(!outcome.ok);
    NAS_CHECK_EQ(outcome.error, NasError::BadExtendedProtocolDiscriminator);
  }
}

NAS_TEST(rejects_truncated_messages) {
  NAS_CHECK_EQ(parseNasMessage(ByteSpan{}).error, NasError::EmptyMessage);

  ByteVector oneByte = {kEpd5gmm};
  NAS_CHECK_EQ(parseNasMessage(ByteSpan(oneByte)).error,
               NasError::TruncatedMessage);

  ByteVector plainMissingType = {kEpd5gmm, 0x00};
  NAS_CHECK_EQ(parseNasMessage(ByteSpan(plainMissingType)).error,
               NasError::TruncatedMessage);

  ByteVector shortProtected = {kEpd5gmm, 0x01, 0x00, 0x00, 0x00};
  NAS_CHECK_EQ(parseNasMessage(ByteSpan(shortProtected)).error,
               NasError::TruncatedSecurityHeader);
}

NAS_TEST(rejects_reserved_security_header_types) {
  for (uint8_t type = 5; type <= 0x0F; ++type) {
    ByteVector pdu = {kEpd5gmm, static_cast<uint8_t>(type)};
    ParseOutcome outcome = parseNasMessage(ByteSpan(pdu));
    NAS_CHECK(!outcome.ok);
    NAS_CHECK_EQ(outcome.error, NasError::ReservedSecurityHeaderType);
  }
}

NAS_TEST(strict_spare_nibble_validation_is_configurable) {
  // Octet 2 = 0x10: spare half octet 1, security header type 0 (plain).
  ByteVector pdu = {kEpd5gmm, 0x10, kMsgRegistrationRequest};

  ParseOutcome strict = parseNasMessage(ByteSpan(pdu));
  NAS_CHECK(!strict.ok);
  NAS_CHECK_EQ(strict.error, NasError::NonZeroSpareBits);

  ParseOptions lenient;
  lenient.rejectNonZeroSpare = false;
  ParseOutcome accepted = parseNasMessage(ByteSpan(pdu), lenient);
  NAS_CHECK_MSG(accepted.ok, accepted.detail);
  NAS_CHECK_EQ(accepted.message.securityHeaderType,
               SecurityHeaderType::Plain);
  NAS_CHECK_EQ(accepted.message.spareNibble, 1u);
}

NAS_TEST(rejects_integrity_protected_message_without_plain_inner) {
  ByteVector pdu = hexBytes("7e010000000000000001aabbcc");
  ParseOutcome outcome = parseNasMessage(ByteSpan(pdu));
  NAS_CHECK(!outcome.ok);
  NAS_CHECK_EQ(outcome.error, NasError::MalformedInnerMessage);
}

NAS_TEST(nas_security_algorithms_octet_codec) {
  NAS_CHECK_EQ(encodeNasSecurityAlgorithms(IntegrityAlgorithm::EIA2_AesCmac,
                                          CipherAlgorithm::Null),
               0x20u);
  AlgorithmSelection decoded = decodeNasSecurityAlgorithms(0x22);
  NAS_CHECK_EQ(decoded.integrity, IntegrityAlgorithm::EIA2_AesCmac);
  NAS_CHECK_EQ(decoded.cipher, CipherAlgorithm::NEA2_AesCtr);

  for (unsigned integrity = 0; integrity <= 3; ++integrity) {
    for (unsigned cipher = 0; cipher <= 3; ++cipher) {
      uint8_t octet = encodeNasSecurityAlgorithms(
          static_cast<IntegrityAlgorithm>(integrity),
          static_cast<CipherAlgorithm>(cipher));
      AlgorithmSelection roundTrip = decodeNasSecurityAlgorithms(octet);
      NAS_CHECK_EQ(static_cast<uint8_t>(roundTrip.integrity),
                   static_cast<uint8_t>(integrity));
      NAS_CHECK_EQ(static_cast<uint8_t>(roundTrip.cipher),
                   static_cast<uint8_t>(cipher));
    }
  }
}
