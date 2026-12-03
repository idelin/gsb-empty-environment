#pragma once

#include "nas5g/context.hpp"
#include "nas5g/types.hpp"

namespace nas5g {

// Parameters for building a security-protected 5GMM NAS PDU with a valid
// 128-NIA2 (AES-CMAC) MAC. The caller supplies the complete inner plain NAS
// message (starting with EPD 0x7E and security header type 0x00).
struct ProtectedMessageRequest {
  Direction direction = Direction::Uplink;
  SecurityHeaderType headerType = SecurityHeaderType::IntegrityProtected;
  uint32_t count = 0;
  Key128 kNasInt{};
  Key128 kNasEnc{};
  AlgorithmSelection algorithms;
  ByteSpan innerMessage;
};

// Serializes a security-protected NAS PDU:
//   0x7E | SHT(1 octet) | MAC(4, computed) | NAS COUNT(4, BE) | inner
// For ciphered header types (2/4) with 128-NEA2 the inner message is
// AES-CTR ciphered before the MAC is computed over the wire bytes (with the
// MAC field zeroed), exactly as TS 24.501/TS 33.501 require.
ByteVector buildProtectedNasMessage(const ProtectedMessageRequest& request);

// Convenience: builds a plain Security Mode Complete inner message
// (0x7E 0x00 0x5E) with optional information elements.
ByteVector buildSecurityModeCompleteInner(ByteSpan informationElements = {});

// Convenience: builds a plain Security Mode Command inner message containing
// the selected NAS security algorithms octet at its mandatory position
// (immediately after the message type).
ByteVector buildSecurityModeCommandInner(AlgorithmSelection selection,
                                          ByteSpan trailingIes = {});

}  // namespace nas5g
