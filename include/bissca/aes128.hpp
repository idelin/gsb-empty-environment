#pragma once

#include "bissca/common.hpp"

namespace bissca {

// AES-128 (FIPS 197) block cipher plus the modes used by the BISS-CA profile:
//   * AES-128-CBC with PKCS#7 padding for ECM control-word envelopes;
//   * AES-128-CBC ciphertext-stealing (CS3) for in-place, length-preserving
//     descrambling of fixed-size 188-byte MPEG-TS payloads.

class Aes128 {
public:
    static constexpr size_t KEY_SIZE = 16;
    static constexpr size_t BLOCK_SIZE = 16;

    explicit Aes128(const Bytes& key);
    explicit Aes128(const uint8_t key[KEY_SIZE]);

    void encryptBlock(const uint8_t in[BLOCK_SIZE], uint8_t out[BLOCK_SIZE]) const;
    void decryptBlock(const uint8_t in[BLOCK_SIZE], uint8_t out[BLOCK_SIZE]) const;

private:
    void expandKey();
    uint8_t roundKeys_[176]; // 11 round keys * 16 bytes
};

// PKCS#7 padded CBC. Throws CryptoError on bad input / padding.
Bytes aes128CbcEncrypt(const Bytes& key, const Bytes& iv, const Bytes& plaintext);
Bytes aes128CbcDecrypt(const Bytes& key, const Bytes& iv, const Bytes& ciphertext);

// Raw CBC over block-aligned buffers (no padding). lengths must be a multiple
// of 16 and iv must be 16 bytes.
void aes128CbcEncryptBlocks(const Aes128& aes, const uint8_t* iv,
                            const uint8_t* in, size_t len, uint8_t* out);
void aes128CbcDecryptBlocks(const Aes128& aes, const uint8_t* iv,
                            const uint8_t* in, size_t len, uint8_t* out);

// Length-preserving CBC-CTS (CS3). Works for any length >= 16; block-aligned
// lengths reduce to ordinary CBC. Output has exactly input length.
Bytes aes128CbcCtsEncrypt(const Bytes& key, const Bytes& iv, const Bytes& plaintext);
Bytes aes128CbcCtsDecrypt(const Bytes& key, const Bytes& iv, const Bytes& ciphertext);

} // namespace bissca
