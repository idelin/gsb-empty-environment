// Self-contained FIPS-197 AES-128 + RFC 4493 CMAC implementation.
#include "lorawan11/aes.hpp"

#include <cstring>

namespace lorawan11 {

namespace {

constexpr uint8_t kSBox[256] = {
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
    0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

constexpr uint8_t kRcon[11] = {
    0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36,
};

// GF(2^8) multiplication by the constants used by MixColumns.
uint8_t gfMul(uint8_t a, uint8_t b) {
    uint8_t result = 0;
    for (int i = 0; i < 8; ++i) {
        if ((b & 1u) != 0) {
            result = static_cast<uint8_t>(result ^ a);
        }
        const uint8_t high = static_cast<uint8_t>(a & 0x80u);
        a = static_cast<uint8_t>(a << 1);
        if (high != 0) {
            a = static_cast<uint8_t>(a ^ 0x1bu);
        }
        b = static_cast<uint8_t>(b >> 1);
    }
    return result;
}

void subBytes(uint8_t state[16]) {
    for (int i = 0; i < 16; ++i) {
        state[i] = kSBox[state[i]];
    }
}

// State is column-major: state[4*column + row].
void shiftRows(uint8_t state[16]) {
    uint8_t tmp[16];
    std::memcpy(tmp, state, 16);
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            const int srcCol = (col + row) % 4;  // row r shifts left by r
            state[4 * col + row] = tmp[4 * srcCol + row];
        }
    }
}

void mixColumns(uint8_t state[16]) {
    for (int col = 0; col < 4; ++col) {
        uint8_t* s = state + 4 * col;
        const uint8_t a0 = s[0];
        const uint8_t a1 = s[1];
        const uint8_t a2 = s[2];
        const uint8_t a3 = s[3];
        s[0] = static_cast<uint8_t>(gfMul(a0, 2) ^ gfMul(a1, 3) ^
                                   gfMul(a2, 1) ^ gfMul(a3, 1));
        s[1] = static_cast<uint8_t>(gfMul(a0, 1) ^ gfMul(a1, 2) ^
                                   gfMul(a2, 3) ^ gfMul(a3, 1));
        s[2] = static_cast<uint8_t>(gfMul(a0, 1) ^ gfMul(a1, 1) ^
                                   gfMul(a2, 2) ^ gfMul(a3, 3));
        s[3] = static_cast<uint8_t>(gfMul(a0, 3) ^ gfMul(a1, 1) ^
                                   gfMul(a2, 1) ^ gfMul(a3, 2));
    }
}

void addRoundKey(uint8_t state[16], const uint8_t roundKey[16]) {
    for (int i = 0; i < 16; ++i) {
        state[i] = static_cast<uint8_t>(state[i] ^ roundKey[i]);
    }
}

void leftShift128(const uint8_t input[16], uint8_t output[16]) {
    uint8_t carry = 0;
    for (int i = 15; i >= 0; --i) {
        const uint8_t nextCarry = static_cast<uint8_t>(input[i] >> 7);
        output[i] = static_cast<uint8_t>((input[i] << 1) | carry);
        carry = nextCarry;
    }
}

}  // namespace

Aes128::Aes128(const Key128& key) {
    // Key expansion into 11 round keys (176 bytes).
    std::memcpy(round_keys_, key.data(), 16);
    for (int round = 1; round <= 10; ++round) {
        uint8_t* previous = round_keys_ + (round - 1) * 16;
        uint8_t* current = round_keys_ + round * 16;
        std::memcpy(current, previous, 16);

        // RotWord on the last word of the previous round key.
        uint8_t temp[4] = {previous[13], previous[14], previous[15], previous[12]};
        for (int i = 0; i < 4; ++i) {
            temp[i] = kSBox[temp[i]];
        }
        temp[0] = static_cast<uint8_t>(temp[0] ^ kRcon[round]);

        for (int word = 0; word < 4; ++word) {
            current[word] ^= temp[word];
            current[4 + word] ^= current[word];
            current[8 + word] ^= current[4 + word];
            current[12 + word] ^= current[8 + word];
        }
    }
}

void Aes128::encryptBlock(const uint8_t in[16], uint8_t out[16]) const {
    uint8_t state[16];
    std::memcpy(state, in, 16);

    addRoundKey(state, round_keys_);
    for (int round = 1; round < 10; ++round) {
        subBytes(state);
        shiftRows(state);
        mixColumns(state);
        addRoundKey(state, round_keys_ + round * 16);
    }
    subBytes(state);
    shiftRows(state);
    addRoundKey(state, round_keys_ + 10 * 16);

    std::memcpy(out, state, 16);
}

Key128 aesEcbEncryptBlock(const Key128& key, const uint8_t block[16]) {
    Aes128 cipher(key);
    Key128 out{};
    cipher.encryptBlock(block, out.data());
    return out;
}

void aesCmac(const Key128& key, const uint8_t* message, std::size_t length,
             uint8_t mac[16]) {
    const Aes128 cipher(key);

    // Subkey generation: L = AES_K(0^128); K1/K2 per RFC 4493.
    const uint8_t zeroBlock[16] = {};
    uint8_t lBlock[16];
    cipher.encryptBlock(zeroBlock, lBlock);

    uint8_t k1[16];
    leftShift128(lBlock, k1);
    if ((lBlock[0] & 0x80u) != 0) {
        k1[15] = static_cast<uint8_t>(k1[15] ^ 0x87u);
    }

    uint8_t k2[16];
    leftShift128(k1, k2);
    if ((k1[0] & 0x80u) != 0) {
        k2[15] = static_cast<uint8_t>(k2[15] ^ 0x87u);
    }

    // Select and build the final (possibly padded) block.
    uint8_t lastBlock[16] = {};
    const std::size_t fullBlocks = length / 16;
    const std::size_t remainder = length % 16;

    std::size_t blockCount = 0;
    if (length == 0) {
        lastBlock[0] = 0x80;
        for (int i = 0; i < 16; ++i) {
            lastBlock[i] ^= k2[i];
        }
        blockCount = 1;
    } else if (remainder == 0) {
        blockCount = fullBlocks;
        const uint8_t* last = message + (fullBlocks - 1) * 16;
        std::memcpy(lastBlock, last, 16);
        for (int i = 0; i < 16; ++i) {
            lastBlock[i] ^= k1[i];
        }
    } else {
        blockCount = fullBlocks + 1;
        const uint8_t* last = message + fullBlocks * 16;
        std::memcpy(lastBlock, last, remainder);
        lastBlock[remainder] = 0x80;
        for (int i = 0; i < 16; ++i) {
            lastBlock[i] ^= k2[i];
        }
    }

    uint8_t x[16] = {};
    for (std::size_t block = 0; block < blockCount; ++block) {
        uint8_t current[16];
        if (block == blockCount - 1) {
            std::memcpy(current, lastBlock, 16);
        } else {
            std::memcpy(current, message + block * 16, 16);
        }
        for (int i = 0; i < 16; ++i) {
            current[i] = static_cast<uint8_t>(current[i] ^ x[i]);
        }
        uint8_t nextX[16];
        cipher.encryptBlock(current, nextX);
        std::memcpy(x, nextX, 16);
    }

    std::memcpy(mac, x, 16);
}

void aesCmac(const Key128& key, ByteView message, uint8_t mac[16]) {
    aesCmac(key, message.data(), message.size(), mac);
}

}  // namespace lorawan11
