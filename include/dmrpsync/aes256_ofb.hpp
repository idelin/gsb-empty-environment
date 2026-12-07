#pragma once

#include <cstddef>
#include <cstdint>

#include "dmrpsync/common.hpp"

namespace dmrpsync {

// FIPS-197 AES block cipher restricted to the forward (encryption) primitive.
// OFB keystream generation only needs AES encryption of the feedback block.
class Aes256Block {
public:
    explicit Aes256Block(const uint8_t key[AES256_KEY_BYTES]);

    // Encrypt one 16-byte block. in and out may alias? They must not overlap.
    void encryptBlock(const uint8_t in[AES_BLOCK_BYTES],
                      uint8_t out[AES_BLOCK_BYTES]) const;

private:
    uint8_t roundKeys_[15][AES_BLOCK_BYTES];
};

// AES-256 in Output-Feedback mode. The keystream is
//   K_0 = IV; K_i = AES-256-Encrypt(Key, K_{i-1});
// and plaintext/ciphertext are combined with K via XOR. Encryption and
// decryption use the identical operation.
class Aes256Ofb {
public:
    Aes256Ofb(const uint8_t key[AES256_KEY_BYTES],
              const uint8_t iv[AES_BLOCK_BYTES]);

    // XOR `length` bytes in place with the continuous OFB keystream.
    void apply(uint8_t* data, size_t length);

    // Fill `length` bytes with keystream bytes (advances the stream state).
    void generateKeystream(uint8_t* out, size_t length);

    // Restart the keystream from a fresh IV.
    void resetIv(const uint8_t iv[AES_BLOCK_BYTES]);

private:
    void refill();

    Aes256Block aes_;
    uint8_t feedback_[AES_BLOCK_BYTES];
    uint8_t stream_[AES_BLOCK_BYTES];
    unsigned used_ = AES_BLOCK_BYTES; // consumed bytes in stream_
};

// One-shot OFB transform over a contiguous buffer.
Bytes aes256OfbCrypt(const uint8_t key[AES256_KEY_BYTES],
                      const uint8_t iv[AES_BLOCK_BYTES],
                      const uint8_t* input, size_t length);

// Map the 32-bit Message Indicator to the 16-byte OFB IV used by this
// component: MI encoded big-endian in the leading four octets, zero fill.
// The mapping is deterministic and injective over MI values.
void miToIv(uint32_t mi, uint8_t iv[AES_BLOCK_BYTES]);

} // namespace dmrpsync
