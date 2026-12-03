#include "nas5g/message.hpp"

#include "nas5g/bytes.hpp"

#include <cstdio>

namespace nas5g {

namespace {

ParseOutcome fail(NasError error, std::string detail) {
  ParseOutcome outcome;
  outcome.ok = false;
  outcome.error = error;
  outcome.detail = std::move(detail);
  return outcome;
}

std::string hexByte(uint8_t value) {
  char buffer[8];
  std::snprintf(buffer, sizeof(buffer), "0x%02X", value);
  return buffer;
}

}  // namespace

ParseOutcome parseNasMessage(ByteSpan pdu, ParseOptions options) {
  if (pdu.empty()) {
    return fail(NasError::EmptyMessage, "received zero-length NAS PDU");
  }
  if (pdu.size() < 2) {
    return fail(NasError::TruncatedMessage,
                "need at least EPD and security header type octet");
  }

  ParsedNasMessage parsed;
  parsed.raw = pdu;
  parsed.epd = pdu[0];
  parsed.headerOctet2 = pdu[1];
  parsed.spareNibble = static_cast<uint8_t>(pdu[1] >> 4);
  uint8_t headerTypeNibble = static_cast<uint8_t>(pdu[1] & 0x0F);

  if (options.requireEpd5gmm && parsed.epd != kEpd5gmm) {
    return fail(NasError::BadExtendedProtocolDiscriminator,
                "expected EPD 0x7E (5GMM) but found " + hexByte(parsed.epd));
  }

  if (options.rejectNonZeroSpare && parsed.spareNibble != 0) {
    return fail(NasError::NonZeroSpareBits,
                "spare half octet is " + hexByte(parsed.spareNibble) +
                    " but shall be zero");
  }

  if (!isDefinedSecurityHeaderType(headerTypeNibble)) {
    return fail(NasError::ReservedSecurityHeaderType,
                "security header type " + hexByte(headerTypeNibble) +
                    " is reserved/undefined (only 0..4 are defined)");
  }
  parsed.securityHeaderType =
      static_cast<SecurityHeaderType>(headerTypeNibble);

  if (headerTypeNibble == static_cast<uint8_t>(SecurityHeaderType::Plain)) {
    if (pdu.size() < 3) {
      return fail(NasError::TruncatedMessage,
                  "plain NAS message is missing the message type octet");
    }
    parsed.messageType = pdu[2];
    parsed.messageTypeKnown = true;
    parsed.payload = pdu.subspan(2);
    ParseOutcome outcome;
    outcome.ok = true;
    outcome.message = std::move(parsed);
    return outcome;
  }

  parsed.securityProtected = true;
  if (pdu.size() < 10) {
    return fail(NasError::TruncatedSecurityHeader,
                "security protected message requires 4 MAC octets and 4 "
                "NAS COUNT octets after the first two header octets");
  }

  parsed.macField = pdu.subspan(2, 4);
  parsed.countField = pdu.subspan(6, 4);
  parsed.mac = readBe32(pdu.data() + 2);
  parsed.nasCount = readBe32(pdu.data() + 6);
  parsed.payload = pdu.subspan(10);

  // Integrity-only protected messages carry the plain encapsulated NAS
  // message in cleartext, so its message type is directly observable.
  bool ciphered =
      parsed.securityHeaderType ==
          SecurityHeaderType::IntegrityProtectedAndCiphered ||
      parsed.securityHeaderType ==
          SecurityHeaderType::IntegrityProtectedAndCipheredWithNewContext;
  if (!ciphered) {
    if (parsed.payload.size() < 3 || parsed.payload[0] != kEpd5gmm ||
        (parsed.payload[1] & 0x0F) !=
            static_cast<uint8_t>(SecurityHeaderType::Plain)) {
      return fail(NasError::MalformedInnerMessage,
                  "integrity protected message does not encapsulate a plain "
                  "5GMM NAS message");
    }
    parsed.messageType = parsed.payload[2];
    parsed.messageTypeKnown = true;
  }

  ParseOutcome outcome;
  outcome.ok = true;
  outcome.message = std::move(parsed);
  return outcome;
}

ByteVector buildPlainNasMessage(uint8_t messageType,
                               ByteSpan informationElements) {
  ByteVector pdu;
  pdu.reserve(3 + informationElements.size());
  pdu.push_back(kEpd5gmm);
  pdu.push_back(static_cast<uint8_t>(SecurityHeaderType::Plain));
  pdu.push_back(messageType);
  pdu.insert(pdu.end(), informationElements.data(),
             informationElements.data() + informationElements.size());
  return pdu;
}

}  // namespace nas5g
