#pragma once

#include <cstddef>
#include <cstdint>

#include "simcrypt/byte_io.hpp"
#include "simcrypt/sha256.hpp"

namespace simcrypt {

constexpr std::size_t HMAC_SHA256_SIZE = sha256::DIGEST_SIZE;  // 32

// HMAC-SHA256 (RFC 2104). The key may be any length; keys longer than the
// SHA-256 block size are hashed first.
void hmacSha256Raw(const std::uint8_t* key, std::size_t key_length,
                   const std::uint8_t* message, std::size_t message_length,
                   std::uint8_t out[HMAC_SHA256_SIZE]);

Bytes hmacSha256(const Bytes& key, const std::uint8_t* message,
                 std::size_t message_length);
Bytes hmacSha256(const Bytes& key, const Bytes& message);

// Length-aware constant-time comparison. Returns true only when both buffers
// have the same length and every byte matches; the compare loop always runs
// over the expected tag length.
bool constantTimeEqual(const std::uint8_t* expected,
                       const std::uint8_t* actual, std::size_t length) noexcept;
bool constantTimeEqual(const Bytes& expected, const Bytes& actual) noexcept;

}  // namespace simcrypt
