#pragma once

#include "ldacs/common.hpp"

namespace ldacs {

// HMAC-SHA-256 (RFC 2104) built on the in-tree SHA-256.
void hmacSha256(const uint8_t* key, size_t keyLength,
                const uint8_t* message, size_t messageLength,
                uint8_t output[HMAC_TAG_SIZE]);

void hmacSha256(const Key32& key, const Bytes& message, MacTag& output);

// Returns true only when tag matches the computed MAC in constant time.
bool hmacSha256Verify(const uint8_t* key, size_t keyLength,
                      const uint8_t* message, size_t messageLength,
                      const uint8_t* tag, size_t tagLength);

} // namespace ldacs
