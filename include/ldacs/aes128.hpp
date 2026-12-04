#pragma once

#include "ldacs/common.hpp"

namespace ldacs {

// AES-128 block cipher (FIPS 197), self-contained. The library only needs the
// forward block transform for AES-GCM, but both directions are exposed so the
// primitive can be validated against the FIPS-197 known-answer vector.
class Aes128 {
public:
    explicit Aes128(const Key16& key);

    void encryptBlock(const uint8_t input[16], uint8_t output[16]) const;
    void decryptBlock(const uint8_t input[16], uint8_t output[16]) const;

private:
    uint8_t roundKeys_[176] = {};
};

// GF(2^8) multiplication with the AES reducing polynomial x^8 + x^4 + x^3 + x + 1.
uint8_t aesGfMul(uint8_t a, uint8_t b);

} // namespace ldacs
