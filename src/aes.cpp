#include "felica/crypto.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>

namespace felica {
namespace {

constexpr std::array<Byte, 256> kSbox = {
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
    0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16
};

constexpr std::array<Byte, 256> kInvSbox = {
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38,
    0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
    0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87,
    0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
    0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d,
    0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
    0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2,
    0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
    0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16,
    0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
    0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda,
    0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
    0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a,
    0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
    0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02,
    0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
    0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea,
    0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
    0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85,
    0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
    0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89,
    0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
    0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20,
    0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
    0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31,
    0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
    0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d,
    0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
    0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0,
    0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26,
    0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d
};

constexpr std::array<Byte, 10> kRcon = {
    0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36
};

Byte gmul(Byte lhs, Byte rhs) noexcept {
    Byte result = 0;
    for (int i = 0; i < 8; ++i) {
        if ((rhs & 0x01U) != 0U) {
            result ^= lhs;
        }
        const bool high = (lhs & 0x80U) != 0U;
        lhs = static_cast<Byte>(lhs << 1);
        if (high) {
            lhs ^= 0x1bU;
        }
        rhs = static_cast<Byte>(rhs >> 1);
    }
    return result;
}

void addRoundKey(Byte state[16], const Byte* round_key) noexcept {
    for (std::size_t i = 0; i < 16; ++i) {
        state[i] ^= round_key[i];
    }
}

void subBytes(Byte state[16]) noexcept {
    for (std::size_t i = 0; i < 16; ++i) {
        state[i] = kSbox[state[i]];
    }
}

void invSubBytes(Byte state[16]) noexcept {
    for (std::size_t i = 0; i < 16; ++i) {
        state[i] = kInvSbox[state[i]];
    }
}

void shiftRows(Byte state[16]) noexcept {
    Byte tmp[16];
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t col = 0; col < 4; ++col) {
            tmp[row + 4 * col] = state[row + 4 * ((col + row) % 4)];
        }
    }
    std::memcpy(state, tmp, sizeof(tmp));
}

void invShiftRows(Byte state[16]) noexcept {
    Byte tmp[16];
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t col = 0; col < 4; ++col) {
            tmp[row + 4 * ((col + row) % 4)] = state[row + 4 * col];
        }
    }
    std::memcpy(state, tmp, sizeof(tmp));
}

void mixColumns(Byte state[16]) noexcept {
    for (std::size_t col = 0; col < 4; ++col) {
        const Byte a0 = state[4 * col + 0];
        const Byte a1 = state[4 * col + 1];
        const Byte a2 = state[4 * col + 2];
        const Byte a3 = state[4 * col + 3];
        state[4 * col + 0] = static_cast<Byte>(
            gmul(a0, 0x02) ^ gmul(a1, 0x03) ^ a2 ^ a3);
        state[4 * col + 1] = static_cast<Byte>(
            a0 ^ gmul(a1, 0x02) ^ gmul(a2, 0x03) ^ a3);
        state[4 * col + 2] = static_cast<Byte>(
            a0 ^ a1 ^ gmul(a2, 0x02) ^ gmul(a3, 0x03));
        state[4 * col + 3] = static_cast<Byte>(
            gmul(a0, 0x03) ^ a1 ^ a2 ^ gmul(a3, 0x02));
    }
}

void invMixColumns(Byte state[16]) noexcept {
    for (std::size_t col = 0; col < 4; ++col) {
        const Byte a0 = state[4 * col + 0];
        const Byte a1 = state[4 * col + 1];
        const Byte a2 = state[4 * col + 2];
        const Byte a3 = state[4 * col + 3];
        state[4 * col + 0] = static_cast<Byte>(gmul(a0, 0x0e) ^ gmul(a1, 0x0b) ^
                                                gmul(a2, 0x0d) ^ gmul(a3, 0x09));
        state[4 * col + 1] = static_cast<Byte>(gmul(a0, 0x09) ^ gmul(a1, 0x0e) ^
                                                gmul(a2, 0x0b) ^ gmul(a3, 0x0d));
        state[4 * col + 2] = static_cast<Byte>(gmul(a0, 0x0d) ^ gmul(a1, 0x09) ^
                                                gmul(a2, 0x0e) ^ gmul(a3, 0x0b));
        state[4 * col + 3] = static_cast<Byte>(gmul(a0, 0x0b) ^ gmul(a1, 0x0d) ^
                                                gmul(a2, 0x09) ^ gmul(a3, 0x0e));
    }
}

}  // namespace

Aes128::Aes128(const Key& key) noexcept {
    for (std::size_t i = 0; i < 16; ++i) {
        round_keys_[i] = key[i];
    }

    int rcon_index = 0;
    for (std::size_t i = 16; i < round_keys_.size(); i += 4) {
        Byte temp[4] = {
            round_keys_[i - 4],
            round_keys_[i - 3],
            round_keys_[i - 2],
            round_keys_[i - 1]
        };

        if ((i / 4) % 4 == 0) {
            const Byte first = temp[0];
            temp[0] = static_cast<Byte>(kSbox[temp[1]] ^ kRcon[static_cast<std::size_t>(rcon_index++)]);
            temp[1] = kSbox[temp[2]];
            temp[2] = kSbox[temp[3]];
            temp[3] = kSbox[first];
        }

        round_keys_[i + 0] = static_cast<Byte>(round_keys_[i - 16] ^ temp[0]);
        round_keys_[i + 1] = static_cast<Byte>(round_keys_[i - 15] ^ temp[1]);
        round_keys_[i + 2] = static_cast<Byte>(round_keys_[i - 14] ^ temp[2]);
        round_keys_[i + 3] = static_cast<Byte>(round_keys_[i - 13] ^ temp[3]);
    }
}

void Aes128::encryptBlock(const Byte in[16], Byte out[16]) const noexcept {
    Byte state[16];
    std::memcpy(state, in, sizeof(state));

    addRoundKey(state, round_keys_.data());
    for (std::size_t round = 1; round < 10; ++round) {
        subBytes(state);
        shiftRows(state);
        mixColumns(state);
        addRoundKey(state, round_keys_.data() + round * 16);
    }
    subBytes(state);
    shiftRows(state);
    addRoundKey(state, round_keys_.data() + 160);
    std::memcpy(out, state, sizeof(state));
}

void Aes128::decryptBlock(const Byte in[16], Byte out[16]) const noexcept {
    Byte state[16];
    std::memcpy(state, in, sizeof(state));

    addRoundKey(state, round_keys_.data() + 160);
    for (std::size_t round = 9; round > 0; --round) {
        invShiftRows(state);
        invSubBytes(state);
        addRoundKey(state, round_keys_.data() + round * 16);
        invMixColumns(state);
    }
    invShiftRows(state);
    invSubBytes(state);
    addRoundKey(state, round_keys_.data());
    std::memcpy(out, state, sizeof(state));
}

Block Aes128::encryptBlock(const Block& input) const noexcept {
    Block output{};
    encryptBlock(input.data(), output.data());
    return output;
}

Block Aes128::decryptBlock(const Block& input) const noexcept {
    Block output{};
    decryptBlock(input.data(), output.data());
    return output;
}

std::vector<Byte> aes128CbcEncryptExact(const Key& key,
                                        const Block& iv,
                                        const std::vector<Byte>& plaintext) {
    if (plaintext.size() % kBlockSize != 0) {
        throw std::invalid_argument("AES-CBC plaintext must be a multiple of 16 bytes");
    }

    Aes128 aes(key);
    Block previous = iv;
    std::vector<Byte> output(plaintext.size());

    for (std::size_t offset = 0; offset < plaintext.size(); offset += kBlockSize) {
        Block input{};
        for (std::size_t i = 0; i < kBlockSize; ++i) {
            input[i] = static_cast<Byte>(plaintext[offset + i] ^ previous[i]);
        }
        Block encrypted = aes.encryptBlock(input);
        for (std::size_t i = 0; i < kBlockSize; ++i) {
            output[offset + i] = encrypted[i];
        }
        previous = encrypted;
    }
    return output;
}

std::vector<Byte> aes128CbcDecryptExact(const Key& key,
                                        const Block& iv,
                                        const std::vector<Byte>& ciphertext) {
    if (ciphertext.size() % kBlockSize != 0) {
        throw std::invalid_argument("AES-CBC ciphertext must be a multiple of 16 bytes");
    }

    Aes128 aes(key);
    Block previous = iv;
    std::vector<Byte> output(ciphertext.size());

    for (std::size_t offset = 0; offset < ciphertext.size(); offset += kBlockSize) {
        Block encrypted{};
        for (std::size_t i = 0; i < kBlockSize; ++i) {
            encrypted[i] = ciphertext[offset + i];
        }
        Block decrypted = aes.decryptBlock(encrypted);
        for (std::size_t i = 0; i < kBlockSize; ++i) {
            output[offset + i] = static_cast<Byte>(decrypted[i] ^ previous[i]);
        }
        previous = encrypted;
    }
    return output;
}

std::vector<Byte> aes128CbcEncryptPkcs7(const Key& key,
                                       const Block& iv,
                                       const std::vector<Byte>& plaintext) {
    const std::size_t padding = kBlockSize - (plaintext.size() % kBlockSize);
    std::vector<Byte> padded = plaintext;
    padded.insert(padded.end(), padding, static_cast<Byte>(padding));
    return aes128CbcEncryptExact(key, iv, padded);
}

std::vector<Byte> aes128CbcDecryptPkcs7(const Key& key,
                                       const Block& iv,
                                       const std::vector<Byte>& ciphertext) {
    if (ciphertext.empty() || ciphertext.size() % kBlockSize != 0) {
        throw std::invalid_argument("AES-CBC ciphertext must contain complete blocks");
    }

    std::vector<Byte> padded = aes128CbcDecryptExact(key, iv, ciphertext);
    const Byte padding = padded.back();
    if (padding == 0 || padding > kBlockSize) {
        throw std::invalid_argument("invalid AES-CBC PKCS#7 padding");
    }
    for (std::size_t i = padded.size() - padding; i < padded.size(); ++i) {
        if (padded[i] != padding) {
            throw std::invalid_argument("invalid AES-CBC PKCS#7 padding");
        }
    }
    padded.resize(padded.size() - padding);
    return padded;
}

}  // namespace felica
