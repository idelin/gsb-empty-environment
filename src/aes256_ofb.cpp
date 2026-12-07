#include "dmrpsync/aes256_ofb.hpp"

#include <cstring>

namespace dmrpsync {

namespace {

// FIPS-197 AES S-box (256 bytes), verified against the FIPS-197 AES-256
// known-answer vector and an independent GF(2^8) inverse/affine generator.
const uint8_t kSbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5,
    0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
    0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc,
    0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a,
    0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
    0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b,
    0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85,
    0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
    0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17,
    0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88,
    0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
    0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9,
    0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6,
    0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
    0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94,
    0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68,
    0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};

uint8_t xtime(uint8_t x) {
    return static_cast<uint8_t>((x << 1) ^ ((x & 0x80u) ? 0x1bu : 0x00u));
}

// State is stored column-major: byte index = 4 * column + row.
void addRoundKey(uint8_t state[16], const uint8_t roundKey[16]) {
    for (int i = 0; i < 16; ++i) {
        state[i] ^= roundKey[i];
    }
}

void subBytes(uint8_t state[16]) {
    for (int i = 0; i < 16; ++i) {
        state[i] = kSbox[state[i]];
    }
}

void shiftRows(uint8_t state[16]) {
    uint8_t tmp[16];
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            tmp[4 * col + row] =
                state[4 * ((col + row) & 3) + row];
        }
    }
    std::memcpy(state, tmp, 16);
}

void mixColumns(uint8_t state[16]) {
    for (int col = 0; col < 4; ++col) {
        uint8_t* a = state + 4 * col;
        const uint8_t a0 = a[0];
        const uint8_t a1 = a[1];
        const uint8_t a2 = a[2];
        const uint8_t a3 = a[3];

        a[0] = static_cast<uint8_t>(
            xtime(a0) ^ (xtime(a1) ^ a1) ^ a2 ^ a3);
        a[1] = static_cast<uint8_t>(
            a0 ^ xtime(a1) ^ (xtime(a2) ^ a2) ^ a3);
        a[2] = static_cast<uint8_t>(
            a0 ^ a1 ^ xtime(a2) ^ (xtime(a3) ^ a3));
        a[3] = static_cast<uint8_t>(
            (xtime(a0) ^ a0) ^ a1 ^ a2 ^ xtime(a3));
    }
}

} // namespace

Aes256Block::Aes256Block(const uint8_t key[AES256_KEY_BYTES]) {
    // AES-256 key expansion: Nk=8 words, Nr=14 rounds, 60 round-key words.
    uint8_t words[60][4];
    for (int i = 0; i < 8; ++i) {
        for (int j = 0; j < 4; ++j) {
            words[i][j] = key[4 * i + j];
        }
    }

    static const uint8_t kRcon[7] = {0x01, 0x02, 0x04, 0x08,
                                     0x10, 0x20, 0x40};

    for (int i = 8; i < 60; ++i) {
        uint8_t temp[4];
        std::memcpy(temp, words[i - 1], 4);

        if (i % 8 == 0) {
            // RotWord followed by SubWord, then XOR Rcon.
            const uint8_t rotated = temp[0];
            temp[0] = kSbox[temp[1]];
            temp[1] = kSbox[temp[2]];
            temp[2] = kSbox[temp[3]];
            temp[3] = kSbox[rotated];
            temp[0] ^= kRcon[i / 8 - 1];
        } else if (i % 8 == 4) {
            // AES-256 extra SubWord step on the odd key schedule column.
            for (int j = 0; j < 4; ++j) {
                temp[j] = kSbox[temp[j]];
            }
        }

        for (int j = 0; j < 4; ++j) {
            words[i][j] = static_cast<uint8_t>(words[i - 8][j] ^ temp[j]);
        }
    }

    for (int round = 0; round <= 14; ++round) {
        for (int col = 0; col < 4; ++col) {
            for (int byteInWord = 0; byteInWord < 4; ++byteInWord) {
                roundKeys_[round][4 * col + byteInWord] =
                    words[4 * round + col][byteInWord];
            }
        }
    }
}

void Aes256Block::encryptBlock(const uint8_t in[AES_BLOCK_BYTES],
                               uint8_t out[AES_BLOCK_BYTES]) const {
    uint8_t state[16];
    std::memcpy(state, in, 16);

    addRoundKey(state, roundKeys_[0]);
    for (int round = 1; round < 14; ++round) {
        subBytes(state);
        shiftRows(state);
        mixColumns(state);
        addRoundKey(state, roundKeys_[round]);
    }
    subBytes(state);
    shiftRows(state);
    addRoundKey(state, roundKeys_[14]);

    std::memcpy(out, state, 16);
}

Aes256Ofb::Aes256Ofb(const uint8_t key[AES256_KEY_BYTES],
                     const uint8_t iv[AES_BLOCK_BYTES])
    : aes_(key) {
    std::memcpy(feedback_, iv, AES_BLOCK_BYTES);
}

void Aes256Ofb::refill() {
    aes_.encryptBlock(feedback_, stream_);
    std::memcpy(feedback_, stream_, AES_BLOCK_BYTES);
    used_ = 0;
}

void Aes256Ofb::apply(uint8_t* data, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        if (used_ == AES_BLOCK_BYTES) {
            refill();
        }
        data[i] ^= stream_[used_++];
    }
}

void Aes256Ofb::generateKeystream(uint8_t* out, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        if (used_ == AES_BLOCK_BYTES) {
            refill();
        }
        out[i] = stream_[used_++];
    }
}

void Aes256Ofb::resetIv(const uint8_t iv[AES_BLOCK_BYTES]) {
    std::memcpy(feedback_, iv, AES_BLOCK_BYTES);
    used_ = AES_BLOCK_BYTES;
}

Bytes aes256OfbCrypt(const uint8_t key[AES256_KEY_BYTES],
                     const uint8_t iv[AES_BLOCK_BYTES],
                     const uint8_t* input, size_t length) {
    Bytes output(length);
    if (length != 0 && input != nullptr) {
        std::memcpy(output.data(), input, length);
    }
    Aes256Ofb engine(key, iv);
    engine.apply(output.data(), length);
    return output;
}

void miToIv(uint32_t mi, uint8_t iv[AES_BLOCK_BYTES]) {
    std::memset(iv, 0, AES_BLOCK_BYTES);
    storeBe32(iv, mi);
}

} // namespace dmrpsync
