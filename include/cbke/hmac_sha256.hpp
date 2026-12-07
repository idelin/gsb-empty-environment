#pragma once

#include "cbke/common.hpp"

namespace cbke {

/// HMAC-SHA-256 (RFC 2104) built on the native SHA-256 implementation.
void hmac_sha256(const std::uint8_t* key, std::size_t key_length,
                 const std::uint8_t* message, std::size_t message_length,
                 std::uint8_t out[32]);

Bytes hmac_sha256(const Bytes& key, const Bytes& message);

/// Constant-time HMAC tag verification.
bool hmac_sha256_verify(const Bytes& key, const Bytes& message,
                       const std::uint8_t tag[32]);
bool hmac_sha256_verify(const Bytes& key, const Bytes& message,
                       const Bytes& tag);

} // namespace cbke
