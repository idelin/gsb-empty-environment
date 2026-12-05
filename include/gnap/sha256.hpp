// SPDX-License-Identifier: MIT
//
// gnap-cpp: zero-dependency cryptographic primitives for the RFC 9635
// (GNAP) protocol core.
//
// This header provides a streaming SHA-256 implementation, HMAC-SHA-256,
// URL-safe Base64 (en/de)coding, constant-time comparison and a CSPRNG
// backed by the operating system. The library itself never performs
// asymmetric signature verification: that work is injected by the embedder
// through the KeyProofVerifier callback (see gnap/key_proof.hpp).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gnap {

/// Streaming SHA-256 (FIPS 180-4). Usage:
/// @code
///   Sha256 h;
///   h.update("abc");
///   std::string digest = h.base64UrlDigest();
/// @endcode
class Sha256 {
public:
  Sha256();

  void update(const std::uint8_t* data, std::size_t len);
  void update(const std::string& bytes);

  /// Finalizes the hash and returns the 32 raw digest bytes. The object is
  /// left in a finalized state; calling finalize() again is undefined-ish
  /// (returns the same digest).
  std::array<std::uint8_t, 32> finalize();

  /// Convenience: finalize and return lowercase hex.
  std::string hexDigest();

  /// Convenience: finalize and return unpadded URL-safe Base64.
  std::string base64UrlDigest();

private:
  void compress(const std::uint8_t block[64]);

  std::uint32_t state_[8];
  std::uint64_t bit_length_ = 0;
  std::uint8_t buffer_[64]{};
  std::size_t buffer_len_ = 0;
  bool finalized_ = false;
  std::array<std::uint8_t, 32> digest_{};
};

/// One-shot SHA-256 over a byte range.
std::array<std::uint8_t, 32> sha256(const std::uint8_t* data, std::size_t len);
std::array<std::uint8_t, 32> sha256(const std::string& bytes);

/// One-shot SHA-256 as lowercase hex.
std::string sha256Hex(const std::string& bytes);

/// Lowercase hex encoding of a digest / arbitrary bytes.
std::string toHex(const std::uint8_t* data, std::size_t len);
std::string toHex(const std::array<std::uint8_t, 32>& digest);

/// Decode a hex string (upper/lower case). Returns an empty vector on error.
std::vector<std::uint8_t> fromHex(const std::string& hex);

/// Standard Base64 encoding (with padding by default).
std::string base64Encode(const std::uint8_t* data, std::size_t len,
                        bool padding = true);
std::string base64Encode(const std::string& bytes, bool padding = true);

/// URL-safe Base64 encoding (`-`/`_`, no padding by default).
std::string base64UrlEncode(const std::uint8_t* data, std::size_t len,
                            bool padding = false);
std::string base64UrlEncode(const std::string& bytes, bool padding = false);

/// URL-safe Base64 of a 32-byte SHA-256 digest, unpadded (RFC 9635 form).
std::string base64UrlDigest(const std::array<std::uint8_t, 32>& digest);

/// Decode Base64 or URL-safe Base64, tolerating missing/extra padding and
/// embedded whitespace. Returns an empty vector if the input is invalid.
std::vector<std::uint8_t> base64Decode(const std::string& encoded);

/// Constant-time byte comparison. Length differences are reported without
/// early exit on the content loop when lengths match.
bool constantTimeEquals(const std::uint8_t* a, std::size_t a_len,
                        const std::uint8_t* b, std::size_t b_len);
bool constantTimeEquals(const std::string& a, const std::string& b);

/// HMAC-SHA-256 (RFC 2104), raw 32-byte output.
std::array<std::uint8_t, 32> hmacSha256(const std::uint8_t* key,
                                         std::size_t key_len,
                                         const std::uint8_t* message,
                                         std::size_t message_len);
std::array<std::uint8_t, 32> hmacSha256(const std::string& key,
                                         const std::string& message);

/// Fill @p out with cryptographically secure random bytes using the OS CSPRNG.
/// Throws std::runtime_error if no entropy source is available.
void secureRandomBytes(std::uint8_t* out, std::size_t len);

/// Generate an opaque URL-safe token of @p nbytes random bytes (no padding).
std::string randomToken(std::size_t nbytes = 32);

}  // namespace gnap
