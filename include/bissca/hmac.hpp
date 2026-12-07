#pragma once

#include "bissca/common.hpp"

namespace bissca {

// HMAC-SHA-256 (RFC 2104). Keys longer than the 64-byte hash block are hashed
// first, exactly as specified.
Bytes hmacSha256(const Bytes& key, const Bytes& message);
Bytes hmacSha256(const uint8_t* key, size_t keyLen,
                 const uint8_t* message, size_t messageLen);

} // namespace bissca
