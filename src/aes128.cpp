#include "rfid/aes128.hpp"

#include <cstring>

namespace rfid::aes {

namespace {

constexpr std::uint8_t kSBox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b,
    0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
    0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26,
    0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2,
    0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
    0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed,
    0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f,
    0x50, 0x3c, 0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
    0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec,
    0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14,
    0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
    0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d,
    0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f,
    0x4b, 0xbd, 0x8b, 0x8a, 0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
    0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11,
    0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f,
    0xb0, 0x54, 0xbb, 0x16};

constexpr std::uint8_t kRoundConstant[10] = {
    0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};

std::uint8_t multiplyGalois(std::uint8_t left, std::uint8_t right) {
    std::uint8_t result = 0;
    for (int bit = 0; bit < 8; ++bit) {
        if ((right & 0x01U) != 0) {
            result ^= left;
        }
        const bool highBitSet = (left & 0x80U) != 0;
        left = static_cast<std::uint8_t>(left << 1);
        if (highBitSet) {
            left ^= 0x1bU;
        }
        right = static_cast<std::uint8_t>(right >> 1);
    }
    return result;
}

const std::array<std::uint8_t, 256>& inverseSBox() {
    static const std::array<std::uint8_t, 256> inverse = [] {
        std::array<std::uint8_t, 256> table{};
        for (std::size_t index = 0; index < 256; ++index) {
            table[kSBox[index]] = static_cast<std::uint8_t>(index);
        }
        return table;
    }();
    return inverse;
}

void addRoundKey(std::array<std::uint8_t, 16>& state,
                 const std::array<std::uint8_t, 176>& roundKeys, int round) {
    const std::size_t offset = static_cast<std::size_t>(round) * 16U;
    for (std::size_t index = 0; index < 16; ++index) {
        state[index] ^= roundKeys[offset + index];
    }
}

void subBytes(std::array<std::uint8_t, 16>& state) {
    for (auto& byte : state) {
        byte = kSBox[byte];
    }
}

void inverseSubBytes(std::array<std::uint8_t, 16>& state) {
    const auto& inverse = inverseSBox();
    for (auto& byte : state) {
        byte = inverse[byte];
    }
}

void shiftRows(std::array<std::uint8_t, 16>& state) {
    std::array<std::uint8_t, 16> original = state;
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            const int sourceColumn = (column + row) & 3;
            state[static_cast<std::size_t>(row + 4 * column)] =
                original[static_cast<std::size_t>(row + 4 * sourceColumn)];
        }
    }
}

void inverseShiftRows(std::array<std::uint8_t, 16>& state) {
    std::array<std::uint8_t, 16> original = state;
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            const int sourceColumn = (column - row + 4) & 3;
            state[static_cast<std::size_t>(row + 4 * column)] =
                original[static_cast<std::size_t>(row + 4 * sourceColumn)];
        }
    }
}

void mixColumns(std::array<std::uint8_t, 16>& state) {
    for (int column = 0; column < 4; ++column) {
        std::size_t base = static_cast<std::size_t>(4 * column);
        const std::uint8_t a0 = state[base + 0];
        const std::uint8_t a1 = state[base + 1];
        const std::uint8_t a2 = state[base + 2];
        const std::uint8_t a3 = state[base + 3];
        state[base + 0] = static_cast<std::uint8_t>(
            multiplyGalois(a0, 2) ^ multiplyGalois(a1, 3) ^ a2 ^ a3);
        state[base + 1] = static_cast<std::uint8_t>(
            a0 ^ multiplyGalois(a1, 2) ^ multiplyGalois(a2, 3) ^ a3);
        state[base + 2] = static_cast<std::uint8_t>(
            a0 ^ a1 ^ multiplyGalois(a2, 2) ^ multiplyGalois(a3, 3));
        state[base + 3] = static_cast<std::uint8_t>(
            multiplyGalois(a0, 3) ^ a1 ^ a2 ^ multiplyGalois(a3, 2));
    }
}

void inverseMixColumns(std::array<std::uint8_t, 16>& state) {
    for (int column = 0; column < 4; ++column) {
        std::size_t base = static_cast<std::size_t>(4 * column);
        const std::uint8_t a0 = state[base + 0];
        const std::uint8_t a1 = state[base + 1];
        const std::uint8_t a2 = state[base + 2];
        const std::uint8_t a3 = state[base + 3];
        state[base + 0] = static_cast<std::uint8_t>(
            multiplyGalois(a0, 14) ^ multiplyGalois(a1, 11) ^
            multiplyGalois(a2, 13) ^ multiplyGalois(a3, 9));
        state[base + 1] = static_cast<std::uint8_t>(
            multiplyGalois(a0, 9) ^ multiplyGalois(a1, 14) ^
            multiplyGalois(a2, 11) ^ multiplyGalois(a3, 13));
        state[base + 2] = static_cast<std::uint8_t>(
            multiplyGalois(a0, 13) ^ multiplyGalois(a1, 9) ^
            multiplyGalois(a2, 14) ^ multiplyGalois(a3, 11));
        state[base + 3] = static_cast<std::uint8_t>(
            multiplyGalois(a0, 11) ^ multiplyGalois(a1, 13) ^
            multiplyGalois(a2, 9) ^ multiplyGalois(a3, 14));
    }
}

}  // namespace

Aes128::Aes128(const AesKey& key) {
    for (std::size_t index = 0; index < 16; ++index) {
        roundKeys_[index] = key[index];
    }

    for (int round = 1; round <= 10; ++round) {
        std::array<std::uint8_t, 4> temporary = {
            roundKeys_[static_cast<std::size_t>((round - 1) * 16 + 12)],
            roundKeys_[static_cast<std::size_t>((round - 1) * 16 + 13)],
            roundKeys_[static_cast<std::size_t>((round - 1) * 16 + 14)],
            roundKeys_[static_cast<std::size_t>((round - 1) * 16 + 15)]};

        const std::uint8_t rotated0 = temporary[1];
        const std::uint8_t rotated1 = temporary[2];
        const std::uint8_t rotated2 = temporary[3];
        const std::uint8_t rotated3 = temporary[0];
        temporary = {kSBox[rotated0], kSBox[rotated1], kSBox[rotated2],
                     kSBox[rotated3]};
        temporary[0] ^= kRoundConstant[round - 1];

        const std::size_t current = static_cast<std::size_t>(round) * 16U;
        const std::size_t previous = static_cast<std::size_t>(round - 1) * 16U;
        for (int index = 0; index < 4; ++index) {
            roundKeys_[current + static_cast<std::size_t>(index)] =
                roundKeys_[previous + static_cast<std::size_t>(index)] ^
                temporary[static_cast<std::size_t>(index)];
        }
        for (int index = 4; index < 16; ++index) {
            roundKeys_[current + static_cast<std::size_t>(index)] =
                roundKeys_[current + static_cast<std::size_t>(index - 4)] ^
                roundKeys_[previous + static_cast<std::size_t>(index)];
        }
    }
}

AesBlock Aes128::encryptBlock(const AesBlock& block) const {
    AesBlock state = block;
    addRoundKey(state, roundKeys_, 0);

    for (int round = 1; round <= 9; ++round) {
        subBytes(state);
        shiftRows(state);
        mixColumns(state);
        addRoundKey(state, roundKeys_, round);
    }

    subBytes(state);
    shiftRows(state);
    addRoundKey(state, roundKeys_, 10);
    return state;
}

AesBlock Aes128::decryptBlock(const AesBlock& block) const {
    AesBlock state = block;
    addRoundKey(state, roundKeys_, 10);

    for (int round = 9; round >= 1; --round) {
        inverseShiftRows(state);
        inverseSubBytes(state);
        addRoundKey(state, roundKeys_, round);
        inverseMixColumns(state);
    }

    inverseShiftRows(state);
    inverseSubBytes(state);
    addRoundKey(state, roundKeys_, 0);
    return state;
}

void Aes128::ecbEncryptBlocks(const std::uint8_t* input, std::size_t blockCount,
                              std::uint8_t* output) const {
    for (std::size_t block = 0; block < blockCount; ++block) {
        AesBlock plain{};
        std::memcpy(plain.data(), input + block * 16U, 16);
        const AesBlock cipher = encryptBlock(plain);
        std::memcpy(output + block * 16U, cipher.data(), 16);
    }
}

void Aes128::ecbDecryptBlocks(const std::uint8_t* input, std::size_t blockCount,
                              std::uint8_t* output) const {
    for (std::size_t block = 0; block < blockCount; ++block) {
        AesBlock cipher{};
        std::memcpy(cipher.data(), input + block * 16U, 16);
        const AesBlock plain = decryptBlock(cipher);
        std::memcpy(output + block * 16U, plain.data(), 16);
    }
}

ByteVector Aes128::ecbEncrypt(const ByteVector& plaintext) const {
    if ((plaintext.size() % 16U) != 0) {
        return {};
    }
    ByteVector ciphertext(plaintext.size());
    ecbEncryptBlocks(plaintext.data(), plaintext.size() / 16U,
                     ciphertext.data());
    return ciphertext;
}

ByteVector Aes128::ecbDecrypt(const ByteVector& ciphertext) const {
    if ((ciphertext.size() % 16U) != 0 || ciphertext.empty()) {
        return {};
    }
    ByteVector plaintext(ciphertext.size());
    ecbDecryptBlocks(ciphertext.data(), ciphertext.size() / 16U,
                     plaintext.data());
    return plaintext;
}

void Aes128::cbcEncryptBlocks(const std::uint8_t* input, std::size_t blockCount,
                              const AesBlock& iv, std::uint8_t* output) const {
    AesBlock previous = iv;
    for (std::size_t block = 0; block < blockCount; ++block) {
        AesBlock chained{};
        for (std::size_t index = 0; index < 16; ++index) {
            chained[index] = input[block * 16U + index] ^ previous[index];
        }
        const AesBlock cipher = encryptBlock(chained);
        std::memcpy(output + block * 16U, cipher.data(), 16);
        previous = cipher;
    }
}

void Aes128::cbcDecryptBlocks(const std::uint8_t* input, std::size_t blockCount,
                              const AesBlock& iv, std::uint8_t* output) const {
    AesBlock previous = iv;
    for (std::size_t block = 0; block < blockCount; ++block) {
        AesBlock cipher{};
        std::memcpy(cipher.data(), input + block * 16U, 16);
        const AesBlock decrypted = decryptBlock(cipher);
        for (std::size_t index = 0; index < 16; ++index) {
            output[block * 16U + index] = decrypted[index] ^ previous[index];
        }
        previous = cipher;
    }
}

ByteVector Aes128::cbcEncrypt(const ByteVector& plaintext,
                              const AesBlock& iv) const {
    if ((plaintext.size() % 16U) != 0) {
        return {};
    }
    ByteVector ciphertext(plaintext.size());
    cbcEncryptBlocks(plaintext.data(), plaintext.size() / 16U, iv,
                     ciphertext.data());
    return ciphertext;
}

ByteVector Aes128::cbcDecrypt(const ByteVector& ciphertext,
                             const AesBlock& iv) const {
    if ((ciphertext.size() % 16U) != 0 || ciphertext.empty()) {
        return {};
    }
    ByteVector plaintext(ciphertext.size());
    cbcDecryptBlocks(ciphertext.data(), ciphertext.size() / 16U, iv,
                     plaintext.data());
    return plaintext;
}

AesBlock Aes128::xorBlocks(const AesBlock& left, const AesBlock& right) {
    AesBlock result{};
    for (std::size_t index = 0; index < 16; ++index) {
        result[index] = static_cast<std::uint8_t>(left[index] ^ right[index]);
    }
    return result;
}

bool Aes128::constantTimeEqual(const AesBlock& left, const AesBlock& right) {
    std::uint8_t difference = 0;
    for (std::size_t index = 0; index < 16; ++index) {
        difference = static_cast<std::uint8_t>(difference ^ (left[index] ^ right[index]));
    }
    return difference == 0;
}

}  // namespace rfid::aes
