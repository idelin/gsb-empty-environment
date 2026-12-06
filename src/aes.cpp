#include "gpon/aes.hpp"

#include <algorithm>
#include <cstring>

namespace gponsec {

namespace {

// FIPS-197 Figure 7: AES substitution table.
constexpr uint8_t kSBox[256] = {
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
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16
};

// Round constants for key expansion (index 1..10/14).
constexpr uint8_t kRoundConstant[15] = {
    0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36,
    0x6c, 0xd8, 0xab, 0x4d
};

uint8_t multiplyByTwo(uint8_t value) {
    return static_cast<uint8_t>((value << 1) ^ ((value & 0x80u) ? 0x1bu : 0x00u));
}

void expandKey(const uint8_t* key, size_t keyLength,
               std::array<uint8_t, 240>& roundKeys, int& keyWords, int& rounds) {
    keyWords = static_cast<int>(keyLength / 4);
    rounds = keyWords + 6;
    const int totalKeyBytes = 16 * (rounds + 1);

    std::memcpy(roundKeys.data(), key, keyLength);

    int generated = static_cast<int>(keyLength);
    int rconIndex = 1;
    uint8_t temp[4];

    while (generated < totalKeyBytes) {
        temp[0] = roundKeys[generated - 4];
        temp[1] = roundKeys[generated - 3];
        temp[2] = roundKeys[generated - 2];
        temp[3] = roundKeys[generated - 1];

        if (generated % static_cast<int>(keyLength) == 0) {
            // RotWord then SubWord, then XOR Rcon.
            const uint8_t rotated = temp[0];
            temp[0] = kSBox[temp[1]];
            temp[1] = kSBox[temp[2]];
            temp[2] = kSBox[temp[3]];
            temp[3] = kSBox[rotated];
            temp[0] ^= kRoundConstant[rconIndex++];
        } else if (keyLength == AES256_KEY_SIZE &&
                   generated % static_cast<int>(keyLength) == 16) {
            // Extra SubWord step for AES-256 key expansion.
            for (uint8_t& byte : temp) {
                byte = kSBox[byte];
            }
        }

        for (int i = 0; i < 4; ++i) {
            roundKeys[generated] = static_cast<uint8_t>(
                roundKeys[generated - keyLength] ^ temp[i]);
            ++generated;
        }
    }
}

void addRoundKey(uint8_t state[16], const uint8_t* roundKey) {
    for (int i = 0; i < 16; ++i) {
        state[i] ^= roundKey[i];
    }
}

void subBytes(uint8_t state[16]) {
    for (int i = 0; i < 16; ++i) {
        state[i] = kSBox[state[i]];
    }
}

// State is column-major: state[row + 4 * column].
void shiftRows(uint8_t state[16]) {
    uint8_t rotated[16];
    std::memcpy(rotated, state, 16);
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            const int sourceColumn = (column + row) % 4; // row r rotates left by r
            state[row + 4 * column] = rotated[row + 4 * sourceColumn];
        }
    }
}

void mixColumns(uint8_t state[16]) {
    for (int column = 0; column < 4; ++column) {
        uint8_t* columnBytes = state + 4 * column;
        const uint8_t a0 = columnBytes[0];
        const uint8_t a1 = columnBytes[1];
        const uint8_t a2 = columnBytes[2];
        const uint8_t a3 = columnBytes[3];

        const uint8_t t0 = multiplyByTwo(a0);
        const uint8_t t1 = multiplyByTwo(a1);
        const uint8_t t2 = multiplyByTwo(a2);
        const uint8_t t3 = multiplyByTwo(a3);

        columnBytes[0] = static_cast<uint8_t>(t0 ^ (t1 ^ a1) ^ a2 ^ a3);
        columnBytes[1] = static_cast<uint8_t>(a0 ^ t1 ^ (t2 ^ a2) ^ a3);
        columnBytes[2] = static_cast<uint8_t>(a0 ^ a1 ^ t2 ^ (t3 ^ a3));
        columnBytes[3] = static_cast<uint8_t>((t0 ^ a0) ^ a1 ^ a2 ^ t3);
    }
}

} // namespace

void Aes::setKey(const uint8_t* key, size_t keyLength) {
    if (key == nullptr || (keyLength != 16 && keyLength != 24 && keyLength != 32)) {
        zeroize();
        keyWords_ = 4;
        rounds_ = 10;
        return;
    }
    expandKey(key, keyLength, roundKeys_, keyWords_, rounds_);
}

void Aes::encryptBlock(const uint8_t input[16], uint8_t output[16]) const {
    uint8_t state[16];
    std::memcpy(state, input, 16);

    addRoundKey(state, roundKeys_.data());
    for (int round = 1; round < rounds_; ++round) {
        subBytes(state);
        shiftRows(state);
        mixColumns(state);
        addRoundKey(state, roundKeys_.data() + round * 16);
    }
    subBytes(state);
    shiftRows(state);
    addRoundKey(state, roundKeys_.data() + rounds_ * 16);

    std::memcpy(output, state, 16);
}

void Aes::zeroize() {
    secureZero(roundKeys_.data(), roundKeys_.size());
    keyWords_ = 4;
    rounds_ = 10;
}

bool Aes::isZeroized() const {
    return isAllZero(roundKeys_.data(), roundKeys_.size());
}

void incrementCounterBlock(std::array<uint8_t, 16>& counter) {
    for (int i = 15; i >= 0; --i) {
        ++counter[i];
        if (counter[i] != 0) {
            break;
        }
    }
}

void aesCtrXor(const Aes& cipher,
               const uint8_t initialCounter[16],
               const uint8_t* input,
               size_t length,
               uint8_t* output) {
    if (input == nullptr || output == nullptr || length == 0) {
        return;
    }
    std::array<uint8_t, 16> counter{};
    std::memcpy(counter.data(), initialCounter, 16);

    size_t offset = 0;
    while (offset < length) {
        uint8_t keystream[16];
        cipher.encryptBlock(counter.data(), keystream);
        const size_t chunk = std::min<size_t>(16, length - offset);
        for (size_t i = 0; i < chunk; ++i) {
            output[offset + i] = static_cast<uint8_t>(input[offset + i] ^ keystream[i]);
        }
        offset += chunk;
        incrementCounterBlock(counter);
    }
}

void aesCtrXorWithKey(const Key128& key,
                       const uint8_t initialCounter[16],
                       const uint8_t* input,
                       size_t length,
                       uint8_t* output) {
    Aes cipher(key);
    aesCtrXor(cipher, initialCounter, input, length, output);
    cipher.zeroize();
}

std::vector<uint8_t> aesCtrCrypt(const Key128& key,
                                 const std::array<uint8_t, 16>& initialCounter,
                                 const std::vector<uint8_t>& input) {
    std::vector<uint8_t> output(input.size());
    if (!input.empty()) {
        aesCtrXorWithKey(key, initialCounter.data(), input.data(), input.size(), output.data());
    }
    return output;
}

} // namespace gponsec
