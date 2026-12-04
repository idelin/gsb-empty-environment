// PANA authentication key derivation and AUTH AVP protection.
//
// Key derivation follows the RFC 5191 shape
//   PANA_AUTH_KEY = PRF+(MSK, PaC_nonce | PAA_nonce | Session_ID | Key_ID)
// with the IKEv2 PRF+ construction (RFC 4306) instantiated over HMAC-SHA-256
// for this engine's HMAC-SHA-256 profile.
//
// The AUTH AVP carries HMAC-SHA-256 over the complete PANA message with the
// AUTH value field replaced by zero bytes of the same length (the AVP
// framing and all padding stay unchanged). Verification is constant-time.
#pragma once

#include "pana/message.hpp"

namespace pana::auth {

// Derive the 32-byte PANA_AUTH_KEY.
Bytes deriveAuthKey(const Bytes& msk, const Bytes& pacNonce, const Bytes& paaNonce,
                    std::uint32_t sessionId, std::uint32_t keyId);

// Build the canonical signed bytes for `message`: a copy whose AUTH AVP value
// is zero-filled to SHA256_MAC_LENGTH_SHA256 (an AUTH AVP is added if absent).
Bytes canonicalAuthenticatedBytes(const PanaMessage& message);

// Compute the AUTH MAC for a message under `key`.
Bytes computeMac(const PanaMessage& message, const Bytes& key);

// Remove any existing AUTH AVP and append a fresh AUTH AVP carrying the MAC.
void attachAuth(PanaMessage& message, const Bytes& key);

// Verify the AUTH AVP of a parsed message against `key`. Requires exactly
// one AUTH AVP with a 32-byte value; returns false on any mismatch.
bool verifyAuth(const PanaMessage& message, const Bytes& key);

// Locate the AUTH AVP and return its value (nullptr if absent).
const Avp* authAvp(const PanaMessage& message);

}  // namespace pana::auth
