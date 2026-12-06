#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "gsb/auth/bytes.hpp"
#include "gsb/auth/error.hpp"

namespace gsb::auth {

constexpr std::size_t kGcmKeySize = 16;   // AES-128
constexpr std::size_t kGcmIvSize = 12;    // 96-bit standard IV
constexpr std::size_t kGcmTagSize = 16;   // full 128-bit tag

// AES-128-GCM authenticated encryption. Returns ciphertext || 16-byte tag.
// On any length/key error returns AuthError::CryptoFailure (or InvalidConfig
// for malformed arguments).
Result<Bytes> gcmSeal(ByteSpan key, ByteSpan iv, ByteSpan aad, ByteSpan plaintext);

// Verifies the tag of `sealed` (ciphertext || tag) in constant time and only
// then returns the plaintext. Tampering/wrong key -> CryptoFailure.
Result<Bytes> gcmOpen(ByteSpan key, ByteSpan iv, ByteSpan aad, ByteSpan sealed);

// Low-level GHASH/GF(2^128) multiplication exposed for tests/KAT.
void gcmGhfMultiply(const std::uint8_t x[16], const std::uint8_t y[16],
                    std::uint8_t output[16]);

}  // namespace gsb::auth
