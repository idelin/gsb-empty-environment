#include "hdcp23/aes128.hpp"

#include <algorithm>
#include <cstring>

namespace hdcp23 {

namespace {

constexpr std::array<std::uint8_t, 256> kSBox = {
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
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};

constexpr std::array<std::uint8_t, 11> kRoundConstants = {
    0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};

std::uint8_t multiply_gf256(std::uint8_t left, std::uint8_t right) {
    std::uint8_t result = 0;
    while (right != 0) {
        if ((right & 1U) != 0) {
            result ^= left;
        }
        const bool high_bit = (left & 0x80U) != 0;
        left = static_cast<std::uint8_t>(left << 1);
        if (high_bit) {
            left ^= 0x1bU;
        }
        right = static_cast<std::uint8_t>(right >> 1);
    }
    return result;
}

void increment_counter(std::array<std::uint8_t, 16>& counter) {
    for (std::size_t i = 16; i-- > 0;) {
        if (++counter[i] != 0) {
            break;
        }
    }
}

}  // namespace

Aes128::Aes128(const Aes128Key& key) {
    std::array<std::uint8_t, 176> expanded{};
    std::memcpy(expanded.data(), key.data(), 16);

    for (std::size_t word = 4; word < 44; ++word) {
        std::array<std::uint8_t, 4> temp{expanded[(word - 1) * 4], expanded[(word - 1) * 4 + 1],
                                         expanded[(word - 1) * 4 + 2], expanded[(word - 1) * 4 + 3]};
        if (word % 4 == 0) {
            const std::uint8_t first = temp[0];
            temp[0] = kSBox[temp[1]];
            temp[1] = kSBox[temp[2]];
            temp[2] = kSBox[temp[3]];
            temp[3] = kSBox[first];
            temp[0] ^= kRoundConstants[word / 4];
        }
        for (std::size_t byte = 0; byte < 4; ++byte) {
            expanded[word * 4 + byte] = expanded[(word - 4) * 4 + byte] ^ temp[byte];
        }
    }
    round_keys_ = expanded;
}

AesBlock Aes128::encrypt_block(const AesBlock& block) const {
    AesBlock state = block;

    for (std::size_t i = 0; i < 16; ++i) {
        state[i] ^= round_keys_[i];
    }

    for (std::size_t round = 1; round <= 10; ++round) {
        for (std::uint8_t& value : state) {
            value = kSBox[value];
        }

        const AesBlock shifted = state;
        state[1] = shifted[5];
        state[5] = shifted[9];
        state[9] = shifted[13];
        state[13] = shifted[1];

        state[2] = shifted[10];
        state[6] = shifted[14];
        state[10] = shifted[2];
        state[14] = shifted[6];

        state[3] = shifted[15];
        state[7] = shifted[3];
        state[11] = shifted[7];
        state[15] = shifted[11];

        if (round != 10) {
            const AesBlock mixed = state;
            for (std::size_t column = 0; column < 4; ++column) {
                const std::uint8_t s0 = mixed[column * 4];
                const std::uint8_t s1 = mixed[column * 4 + 1];
                const std::uint8_t s2 = mixed[column * 4 + 2];
                const std::uint8_t s3 = mixed[column * 4 + 3];
                state[column * 4] = multiply_gf256(s0, 2) ^ multiply_gf256(s1, 3) ^
                                     multiply_gf256(s2, 1) ^ multiply_gf256(s3, 1);
                state[column * 4 + 1] = multiply_gf256(s0, 1) ^ multiply_gf256(s1, 2) ^
                                         multiply_gf256(s2, 3) ^ multiply_gf256(s3, 1);
                state[column * 4 + 2] = multiply_gf256(s0, 1) ^ multiply_gf256(s1, 1) ^
                                         multiply_gf256(s2, 2) ^ multiply_gf256(s3, 3);
                state[column * 4 + 3] = multiply_gf256(s0, 3) ^ multiply_gf256(s1, 1) ^
                                         multiply_gf256(s2, 1) ^ multiply_gf256(s3, 2);
            }
        }

        for (std::size_t i = 0; i < 16; ++i) {
            state[i] ^= round_keys_[round * 16 + i];
        }
    }

    return state;
}

ByteVector aes128_ctr(const Aes128Key& key, AesBlock counter,
                     const std::uint8_t* data, std::size_t size) {
    if (data == nullptr && size != 0) {
        throw ProtocolError("null AES-CTR input");
    }

    const Aes128 cipher(key);
    ByteVector output(size);
    std::size_t offset = 0;
    while (offset < size) {
        const AesBlock keystream = cipher.encrypt_block(counter);
        const std::size_t chunk = std::min<std::size_t>(16, size - offset);
        for (std::size_t i = 0; i < chunk; ++i) {
            output[offset + i] = static_cast<std::uint8_t>(data[offset + i] ^ keystream[i]);
        }
        offset += chunk;
        increment_counter(counter);
    }
    return output;
}

ByteVector aes128_ctr(const Aes128Key& key, const AesBlock& counter, const ByteVector& data) {
    return aes128_ctr(key, counter, data.data(), data.size());
}

}  // namespace hdcp23
