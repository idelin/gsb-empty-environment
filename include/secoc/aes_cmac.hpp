#pragma once

// Optional, zero-dependency AES-128-CMAC adapter for the SecOC callback
// contract. The core verification library does not depend on this header;
// integrations may inject `secoc::aes::aesCmac128Callback` directly.
//
// The AES implementation is a compact FIPS-197 AES-128 (encryption only) plus
// the RFC 4493 CMAC construction. It is validated against the RFC 4493 test
// vectors in the unit test suite.

#include "secoc/cmac.hpp"

#include <cstdint>
#include <cstring>

namespace secoc::aes {

inline constexpr uint8_t kAesSBox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

inline constexpr uint8_t kRcon[11] = {
    0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};

inline uint8_t xtime(uint8_t value) {
    return static_cast<uint8_t>((value << 1) ^ ((value & 0x80u) ? 0x1bu : 0x00u));
}

class Aes128 {
public:
    explicit Aes128(const uint8_t key[16]) { expandKey(key); }

    void encryptBlock(const uint8_t input[16], uint8_t output[16]) const {
        uint8_t state[16];
        std::memcpy(state, input, 16);
        addRoundKey(state, 0);
        for (int round = 1; round <= 9; ++round) {
            subBytes(state);
            shiftRows(state);
            mixColumns(state);
            addRoundKey(state, round);
        }
        subBytes(state);
        shiftRows(state);
        addRoundKey(state, 10);
        std::memcpy(output, state, 16);
    }

private:
    uint8_t roundKey_[176]{};

    void expandKey(const uint8_t key[16]) {
        std::memcpy(roundKey_, key, 16);
        for (int i = 4; i < 44; ++i) {
            uint8_t temp[4];
            std::memcpy(temp, roundKey_ + 4 * (i - 1), 4);
            if (i % 4 == 0) {
                const uint8_t rotated = temp[0];
                temp[0] = temp[1];
                temp[1] = temp[2];
                temp[2] = temp[3];
                temp[3] = rotated;
                for (uint8_t& byte : temp) {
                    byte = kAesSBox[byte];
                }
                temp[0] ^= kRcon[i / 4];
            }
            for (int j = 0; j < 4; ++j) {
                roundKey_[4 * i + j] = roundKey_[4 * (i - 4) + j] ^ temp[j];
            }
        }
    }

    void addRoundKey(uint8_t state[16], int round) const {
        for (int i = 0; i < 16; ++i) {
            state[i] ^= roundKey_[16 * round + i];
        }
    }

    static void subBytes(uint8_t state[16]) {
        for (int i = 0; i < 16; ++i) {
            state[i] = kAesSBox[state[i]];
        }
    }

    static void shiftRows(uint8_t state[16]) {
        // State bytes use the FIPS column-major linear mapping
        // state[r + 4*c] = matrix[r][c]. Row r rotates left by r:
        // new[r][c] = old[r][(c + r) mod 4]. A full temp copy keeps the
        // permutation obviously correct at the non-byte-aligned... (fixed
        // 16-byte AES block, no bit packing involved here).
        uint8_t rotated[16];
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                const int sourceColumn = (column + row) % 4;
                rotated[row + 4 * column] = state[row + 4 * sourceColumn];
            }
        }
        std::memcpy(state, rotated, sizeof(rotated));
    }

    static void mixColumns(uint8_t state[16]) {
        for (int column = 0; column < 4; ++column) {
            uint8_t* columnBytes = state + 4 * column;
            const uint8_t a0 = columnBytes[0];
            const uint8_t a1 = columnBytes[1];
            const uint8_t a2 = columnBytes[2];
            const uint8_t a3 = columnBytes[3];
            const uint8_t diagonal = static_cast<uint8_t>(a0 ^ a1 ^ a2 ^ a3);
            columnBytes[0] = static_cast<uint8_t>(a0 ^ diagonal ^ xtime(static_cast<uint8_t>(a1 ^ a0)));
            columnBytes[1] = static_cast<uint8_t>(a1 ^ diagonal ^ xtime(static_cast<uint8_t>(a2 ^ a1)));
            columnBytes[2] = static_cast<uint8_t>(a2 ^ diagonal ^ xtime(static_cast<uint8_t>(a3 ^ a2)));
            columnBytes[3] = static_cast<uint8_t>(a3 ^ diagonal ^ xtime(static_cast<uint8_t>(a0 ^ a3)));
        }
    }
};

// RFC 4493 AES-128-CMAC. `output` must point to 16 bytes.
inline void cmacAes128(const uint8_t key[16], const uint8_t* message, size_t messageLen,
                        uint8_t output[16]) {
    const Aes128 aes(key);

    uint8_t zeroBlock[16]{};
    uint8_t lBlock[16];
    aes.encryptBlock(zeroBlock, lBlock);

    uint8_t k1[16];
    uint8_t k2[16];
    const uint8_t lMsb = static_cast<uint8_t>(lBlock[0] & 0x80u);
    for (int i = 0; i < 16; ++i) {
        k1[i] = static_cast<uint8_t>((lBlock[i] << 1) | (i < 15 ? (lBlock[i + 1] >> 7) : 0));
    }
    if (lMsb) {
        k1[15] ^= 0x87u;
    }
    const uint8_t k1Msb = static_cast<uint8_t>(k1[0] & 0x80u);
    for (int i = 0; i < 16; ++i) {
        k2[i] = static_cast<uint8_t>((k1[i] << 1) | (i < 15 ? (k1[i + 1] >> 7) : 0));
    }
    if (k1Msb) {
        k2[15] ^= 0x87u;
    }

    uint8_t xBlock[16]{};

    if (messageLen == 0) {
        uint8_t lastBlock[16]{};
        lastBlock[0] = 0x80u;
        for (int i = 0; i < 16; ++i) {
            lastBlock[i] ^= k2[i];
        }
        uint8_t yBlock[16];
        for (int i = 0; i < 16; ++i) {
            yBlock[i] = static_cast<uint8_t>(xBlock[i] ^ lastBlock[i]);
        }
        aes.encryptBlock(yBlock, output);
        return;
    }

    const size_t fullBlocks = messageLen / 16;
    const unsigned remainder = static_cast<unsigned>(messageLen % 16);

    if (remainder == 0) {
        for (size_t block = 0; block + 1 < fullBlocks; ++block) {
            uint8_t yBlock[16];
            for (int i = 0; i < 16; ++i) {
                yBlock[i] = static_cast<uint8_t>(xBlock[i] ^ message[block * 16 + i]);
            }
            aes.encryptBlock(yBlock, xBlock);
        }
        uint8_t lastBlock[16];
        for (int i = 0; i < 16; ++i) {
            lastBlock[i] = message[(fullBlocks - 1) * 16 + i] ^ k1[i];
        }
        uint8_t yBlock[16];
        for (int i = 0; i < 16; ++i) {
            yBlock[i] = static_cast<uint8_t>(xBlock[i] ^ lastBlock[i]);
        }
        aes.encryptBlock(yBlock, output);
    } else {
        for (size_t block = 0; block < fullBlocks; ++block) {
            uint8_t yBlock[16];
            for (int i = 0; i < 16; ++i) {
                yBlock[i] = static_cast<uint8_t>(xBlock[i] ^ message[block * 16 + i]);
            }
            aes.encryptBlock(yBlock, xBlock);
        }
        uint8_t lastBlock[16]{};
        std::memcpy(lastBlock, message + fullBlocks * 16, remainder);
        lastBlock[remainder] = 0x80u;
        for (int i = 0; i < 16; ++i) {
            lastBlock[i] ^= k2[i];
        }
        uint8_t yBlock[16];
        for (int i = 0; i < 16; ++i) {
            yBlock[i] = static_cast<uint8_t>(xBlock[i] ^ lastBlock[i]);
        }
        aes.encryptBlock(yBlock, output);
    }
}

// SecOc CmacCallbackFn adapter using AES-128-CMAC. `user_context` is unused.
inline bool aesCmac128Callback(const uint8_t* key, size_t keyLen,
                               const uint8_t* message, size_t messageLen,
                               uint8_t* macOut, size_t macOutLen, void* /*userContext*/) {
    if (key == nullptr || keyLen != 16 || macOut == nullptr || macOutLen < 16) {
        return false;
    }
    cmacAes128(key, message, messageLen, macOut);
    return true;
}

} // namespace secoc::aes
