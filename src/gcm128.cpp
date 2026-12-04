#include "ldacs/gcm128.hpp"

#include <cstring>

#include "ldacs/aes128.hpp"

namespace ldacs {

namespace {

// GF(2^128) multiplication used by GHASH. The 16-byte block is interpreted as a
// big-endian bit string b0..b127; reduction constant R = 0xe1 || 0^120.
void gf128Multiply(uint8_t x[16], const uint8_t y[16]) {
    uint8_t z[16] = {};
    uint8_t v[16];
    std::memcpy(v, y, 16);

    for (int byte = 0; byte < 16; ++byte) {
        for (int bit = 0; bit < 8; ++bit) {
            if ((x[byte] >> (7 - bit)) & 0x01u) {
                for (int i = 0; i < 16; ++i) {
                    z[i] ^= v[i];
                }
            }

            uint8_t lowestBit = static_cast<uint8_t>(v[15] & 0x01u);
            for (int i = 15; i > 0; --i) {
                v[i] = static_cast<uint8_t>((v[i] >> 1) | ((v[i - 1] & 0x01u) << 7));
            }
            v[0] = static_cast<uint8_t>(v[0] >> 1);
            if (lowestBit != 0) {
                v[0] ^= 0xE1u;
            }
        }
    }
    std::memcpy(x, z, 16);
}

void ghashBlock(uint8_t y[16], const uint8_t block[16], const uint8_t hashSubkey[16]) {
    for (int i = 0; i < 16; ++i) {
        y[i] ^= block[i];
    }
    gf128Multiply(y, hashSubkey);
}

void ghashUpdate(uint8_t y[16], const uint8_t* data, size_t length,
                 const uint8_t hashSubkey[16]) {
    size_t offset = 0;
    while (length >= 16) {
        ghashBlock(y, data + offset, hashSubkey);
        offset += 16;
        length -= 16;
    }
    if (length > 0) {
        uint8_t block[16] = {};
        std::memcpy(block, data + offset, length);
        ghashBlock(y, block, hashSubkey);
    }
}

// Increment the 32-bit big-endian counter in the last four bytes.
void incrementCounter32(uint8_t counter[16]) {
    for (int i = 15; i >= 12; --i) {
        if (++counter[i] != 0) {
            return;
        }
    }
}

// CTR-mode XOR stream. counterBlock is J0; the first keystream block uses
// inc32(J0) per GCM.
void ctrXor(const Aes128& cipher, const uint8_t j0[16],
            const uint8_t* input, size_t length, uint8_t* output) {
    uint8_t counter[16];
    std::memcpy(counter, j0, 16);
    incrementCounter32(counter);

    size_t offset = 0;
    while (length > 0) {
        uint8_t keystream[16];
        cipher.encryptBlock(counter, keystream);
        size_t chunk = length < 16 ? length : 16;
        for (size_t i = 0; i < chunk; ++i) {
            output[offset + i] = static_cast<uint8_t>(input[offset + i] ^ keystream[i]);
        }
        offset += chunk;
        length -= chunk;
        incrementCounter32(counter);
    }
}

void buildJ0(const uint8_t iv[NONCE_SIZE], uint8_t j0[16]) {
    std::memcpy(j0, iv, NONCE_SIZE);
    j0[12] = 0x00;
    j0[13] = 0x00;
    j0[14] = 0x00;
    j0[15] = 0x01;
}

GcmTag computeTag(const Aes128& cipher, const uint8_t hashSubkey[16],
                 const uint8_t j0[16],
                 const uint8_t* aad, size_t aadLength,
                 const uint8_t* ciphertext, size_t ciphertextLength) {
    uint8_t y[16] = {};
    ghashUpdate(y, aad, aadLength, hashSubkey);
    ghashUpdate(y, ciphertext, ciphertextLength, hashSubkey);

    uint8_t lengthBlock[16] = {};
    putBe64(lengthBlock, static_cast<uint64_t>(aadLength) * 8u);
    putBe64(lengthBlock + 8, static_cast<uint64_t>(ciphertextLength) * 8u);
    ghashBlock(y, lengthBlock, hashSubkey);

    GcmTag tag{};
    uint8_t encryptedJ0[16];
    cipher.encryptBlock(j0, encryptedJ0);
    for (int i = 0; i < 16; ++i) {
        tag[i] = static_cast<uint8_t>(y[i] ^ encryptedJ0[i]);
    }
    return tag;
}

} // namespace

bool aesGcmSeal(const Key16& key,
               const uint8_t iv[NONCE_SIZE],
               const uint8_t* aad, size_t aadLength,
               const uint8_t* plaintext, size_t plaintextLength,
               Bytes& ciphertext, GcmTag& tag) {
    if (plaintextLength > MAX_PAYLOAD_SIZE) {
        return false;
    }
    Aes128 cipher(key);

    uint8_t hashSubkey[16];
    uint8_t zeroBlock[16] = {};
    cipher.encryptBlock(zeroBlock, hashSubkey);

    uint8_t j0[16];
    buildJ0(iv, j0);

    ciphertext.resize(plaintextLength);
    if (plaintextLength > 0) {
        ctrXor(cipher, j0, plaintext, plaintextLength, ciphertext.data());
    }
    tag = computeTag(cipher, hashSubkey, j0, aad, aadLength,
                     ciphertext.data(), ciphertext.size());
    return true;
}

bool aesGcmOpen(const Key16& key,
               const uint8_t iv[NONCE_SIZE],
               const uint8_t* aad, size_t aadLength,
               const uint8_t* ciphertext, size_t ciphertextLength,
               const uint8_t tag[GCM_TAG_SIZE],
               Bytes& plaintext) {
    Aes128 cipher(key);

    uint8_t hashSubkey[16];
    uint8_t zero[16] = {};
    cipher.encryptBlock(zero, hashSubkey);

    uint8_t j0[16];
    buildJ0(iv, j0);

    GcmTag expected = computeTag(cipher, hashSubkey, j0, aad, aadLength,
                                 ciphertext, ciphertextLength);
    if (!constantTimeEqual(expected.data(), tag, GCM_TAG_SIZE)) {
        return false;
    }

    plaintext.resize(ciphertextLength);
    if (ciphertextLength > 0) {
        ctrXor(cipher, j0, ciphertext, ciphertextLength, plaintext.data());
    }
    return true;
}

} // namespace ldacs
