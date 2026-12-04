#pragma once

#include "bpsec/bytes.h"

#include <cstdint>

namespace bpsec {

// AES-128 single-block encryption (FIPS-197). `key` must point to 16 bytes,
// `input`/`output` to 16-byte buffers.
void aes128EncryptBlock(const std::uint8_t key[16],
                        const std::uint8_t input[16],
                        std::uint8_t output[16]);

struct GcmResult {
  Bytes ciphertext;
  Bytes tag;  // always 16 bytes (128-bit)
};

// AES-128-GCM authenticated encryption. `iv` MUST be 12 bytes. Returns
// ciphertext (same length as plaintext) and the 16-byte authentication tag.
GcmResult aes128GcmEncrypt(ByteView key, ByteView iv, ByteView aad, ByteView plaintext);

// AES-128-GCM authenticated decryption. Returns true and fills `plaintext`
// only when the supplied 16-byte tag verifies under constant-time comparison.
bool aes128GcmDecrypt(ByteView key, ByteView iv, ByteView aad,
                      ByteView ciphertext, ByteView tag, Bytes& plaintextOut);

}  // namespace bpsec
