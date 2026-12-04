#pragma once

#include "ldacs/common.hpp"

namespace ldacs {

// AES-128-GCM (NIST SP 800-38D) with the standard 12-byte IV/nonce used by the
// LDACS frame nonce builder. AAD is the serialized 16-byte frame header.
//
// Seal produces ciphertext (same length as plaintext) and a 16-byte tag.
// Open verifies the tag in constant time and only then returns plaintext.
bool aesGcmSeal(const Key16& key,
               const uint8_t iv[NONCE_SIZE],
               const uint8_t* aad, size_t aadLength,
               const uint8_t* plaintext, size_t plaintextLength,
               Bytes& ciphertext, GcmTag& tag);

bool aesGcmOpen(const Key16& key,
               const uint8_t iv[NONCE_SIZE],
               const uint8_t* aad, size_t aadLength,
               const uint8_t* ciphertext, size_t ciphertextLength,
               const uint8_t tag[GCM_TAG_SIZE],
               Bytes& plaintext);

} // namespace ldacs
