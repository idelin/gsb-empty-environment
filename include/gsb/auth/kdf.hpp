#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "gsb/auth/bytes.hpp"
#include "gsb/auth/frames.hpp"

namespace gsb::auth {

// HKDF-SHA256 (RFC 5869), exposed for protocol key derivation and KAT tests.
Bytes hkdfExtractSha256(ByteSpan salt, ByteSpan input_key_material);
Bytes hkdfExpandSha256(ByteSpan pseudorandom_key, ByteSpan info, std::size_t length);
Bytes hkdfSha256(ByteSpan salt, ByteSpan ikm, ByteSpan info, std::size_t length);

// Per-direction derived material: AES-128 key, HMAC-SHA256 confirmation key,
// and the 12-byte GCM IV. Direction labels make step 2 and step 3 keys and
// IVs cryptographically distinct (reflection/domain separation).
struct DirectionKeys {
  std::array<std::uint8_t, kGcmKeySize> enc_key{};
  std::array<std::uint8_t, 32> mac_key{};
  std::array<std::uint8_t, kGcmIvSize> gcm_iv{};
};

struct SessionKeyMaterial {
  std::array<std::uint8_t, 32> session_key{};
  DirectionKeys responder_to_initiator;  // protects step 2
  DirectionKeys initiator_to_responder;  // protects step 3
};

// Derive all session material from the long-term shared key and the bilateral
// nonces plus both entity identifiers. The salt is rA || rB so both entities
// contribute entropy (ISO/IEC 11770-2 Mechanism 6 seed contribution).
SessionKeyMaterial deriveSessionKeyMaterial(ByteSpan shared_key,
                                           const std::string& initiator_id,
                                           const std::string& responder_id,
                                           const Nonce& r_a, const Nonce& r_b);

DirectionKeys deriveDirectionKeys(ByteSpan prk, Direction direction,
                                  const std::string& initiator_id,
                                  const std::string& responder_id);

// Key-confirmation tag: truncated HMAC-SHA256 over a domain-separated
// transcript binding direction, target id, both nonces and both ids.
ConfirmTag computeKeyConfirmation(ByteSpan mac_key, Direction direction,
                                  const std::string& target_id,
                                  const std::string& initiator_id,
                                  const std::string& responder_id,
                                  const Nonce& r_a, const Nonce& r_b);

// Canonical confirmation message (also useful for tests/interop).
Bytes buildConfirmationMessage(Direction direction, const std::string& target_id,
                               const std::string& initiator_id,
                               const std::string& responder_id,
                               const Nonce& r_a, const Nonce& r_b);

}  // namespace gsb::auth
