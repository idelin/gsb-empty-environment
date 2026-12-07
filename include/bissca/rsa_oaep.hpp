#pragma once

#include "bissca/bigint.hpp"

namespace bissca {

// RSA-2048 OAEP with SHA-256 and MGF1-SHA-256 (RFC 8017 / PKCS#1 v2.2).
// The host only needs the private decrypt path; the public encrypt path is
// provided so the library can build self-consistent EMM test fixtures and
// CAS-side envelopes without any external crypto dependency.

Bytes mgf1Sha256(const Bytes& seed, size_t length);

// OAEP encode + RSAEP (public exponent). rng supplies the OAEP seed.
Bytes rsaOaepEncrypt(const RsaPublicKey& key, const Bytes& message, Rng& rng);

// RSADP (private exponent) + OAEP decode. Throws OaepDecodeFailed on any
// malformed ciphertext / padding / label mismatch.
Bytes rsaOaepDecrypt(const RsaPrivateKey& key, const Bytes& ciphertext);

// Low-level primitive operations (exposed for tests / cross-checks).
BigInt rsaPublicPrimitive(const RsaPublicKey& key, const BigInt& message);
BigInt rsaPrivatePrimitive(const RsaPrivateKey& key, const BigInt& ciphertext);

} // namespace bissca
