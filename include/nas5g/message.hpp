#pragma once

#include "nas5g/types.hpp"

namespace nas5g {

struct ParseOptions {
  // Require octet 1 to be the 5GMM extended protocol discriminator 0x7E.
  bool requireEpd5gmm = true;
  // Reject a non-zero spare half octet in octet 2 (TS 24.501 codes it zero).
  bool rejectNonZeroSpare = true;
};

// Structured view of a decoded NAS PDU. All spans point into the caller's
// buffer and remain valid only while that buffer is alive.
struct ParsedNasMessage {
  ByteSpan raw;
  uint8_t epd = 0;
  uint8_t headerOctet2 = 0;
  uint8_t spareNibble = 0;
  SecurityHeaderType securityHeaderType = SecurityHeaderType::Plain;
  bool securityProtected = false;

  // Security header fields (valid when securityProtected is true).
  uint32_t mac = 0;
  uint32_t nasCount = 0;
  ByteSpan macField;    // raw octets 3..6  (zero-based [2..6])
  ByteSpan countField;  // raw octets 7..10 (zero-based [6..10])

  // Plain: bytes from the message type octet onward (raw[2..]).
  // Protected: the encapsulated NAS message (raw[10..]); ciphered messages
  // have an encrypted inner payload and no readable message type here.
  ByteSpan payload;

  bool messageTypeKnown = false;
  uint8_t messageType = 0;
};

struct ParseOutcome {
  bool ok = false;
  NasError error = NasError::Ok;
  std::string detail;
  ParsedNasMessage message;
};

// Decodes and structurally validates a 5GS NAS message according to
// TS 24.501 clause 9.2 (message format) and clause 9.3 (security header).
ParseOutcome parseNasMessage(ByteSpan pdu,
                             ParseOptions options = ParseOptions{});

// Builds a plain 5GMM NAS PDU: EPD(0x7E) || SHT(0x00) || message type || IEs.
ByteVector buildPlainNasMessage(uint8_t messageType,
                                ByteSpan informationElements = ByteSpan{});

}  // namespace nas5g
