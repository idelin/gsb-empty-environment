#include "eap_pax/crypto.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>

namespace eap_pax {
namespace crypto {
namespace {

constexpr std::array<std::uint32_t, 64> kSha256K = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

constexpr std::uint32_t rotr(std::uint32_t value, std::uint32_t count) {
    return (value >> count) | (value << (32u - count));
}

constexpr std::array<std::uint8_t, 256> kSbox = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

constexpr std::array<std::uint8_t, 256> kInvSbox = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

constexpr std::uint8_t xtime(std::uint8_t value) {
    return static_cast<std::uint8_t>((value << 1) ^ ((value & 0x80u) ? 0x1bu : 0x00u));
}

std::uint8_t gmul(std::uint8_t left, std::uint8_t right) {
    std::uint8_t result = 0;
    std::uint8_t a = left;
    std::uint8_t b = right;
    for (std::size_t i = 0; i < 8; ++i) {
        if (b & 1u) {
            result ^= a;
        }
        const bool high = (a & 0x80u) != 0;
        a <<= 1;
        if (high) {
            a ^= 0x1bu;
        }
        b >>= 1;
    }
    return result;
}

void add_round_key(std::uint8_t state[16], const std::uint8_t* key) {
    for (std::size_t i = 0; i < 16; ++i) {
        state[i] ^= key[i];
    }
}

void sub_bytes(std::uint8_t state[16], const std::array<std::uint8_t, 256>& box) {
    for (std::size_t i = 0; i < 16; ++i) {
        state[i] = box[state[i]];
    }
}

void shift_rows(std::uint8_t state[16]) {
    std::uint8_t out[16];
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t col = 0; col < 4; ++col) {
            out[4 * col + row] = state[4 * ((col + row) % 4) + row];
        }
    }
    std::memcpy(state, out, sizeof(out));
}

void inv_shift_rows(std::uint8_t state[16]) {
    std::uint8_t out[16];
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t col = 0; col < 4; ++col) {
            out[4 * col + row] = state[4 * ((col + 4 - row) % 4) + row];
        }
    }
    std::memcpy(state, out, sizeof(out));
}

void mix_columns(std::uint8_t state[16]) {
    for (std::size_t col = 0; col < 4; ++col) {
        const std::size_t i = 4 * col;
        const std::uint8_t a0 = state[i];
        const std::uint8_t a1 = state[i + 1];
        const std::uint8_t a2 = state[i + 2];
        const std::uint8_t a3 = state[i + 3];
        state[i] = static_cast<std::uint8_t>(gmul(a0, 2) ^ gmul(a1, 3) ^ a2 ^ a3);
        state[i + 1] = static_cast<std::uint8_t>(a0 ^ gmul(a1, 2) ^ gmul(a2, 3) ^ a3);
        state[i + 2] = static_cast<std::uint8_t>(a0 ^ a1 ^ gmul(a2, 2) ^ gmul(a3, 3));
        state[i + 3] = static_cast<std::uint8_t>(gmul(a0, 3) ^ a1 ^ a2 ^ gmul(a3, 2));
    }
}

void inv_mix_columns(std::uint8_t state[16]) {
    for (std::size_t col = 0; col < 4; ++col) {
        const std::size_t i = 4 * col;
        const std::uint8_t a0 = state[i];
        const std::uint8_t a1 = state[i + 1];
        const std::uint8_t a2 = state[i + 2];
        const std::uint8_t a3 = state[i + 3];
        state[i] = static_cast<std::uint8_t>(gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9));
        state[i + 1] = static_cast<std::uint8_t>(gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13));
        state[i + 2] = static_cast<std::uint8_t>(gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11));
        state[i + 3] = static_cast<std::uint8_t>(gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14));
    }
}

std::uint32_t load_be32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24u) |
           (static_cast<std::uint32_t>(data[1]) << 16u) |
           (static_cast<std::uint32_t>(data[2]) << 8u) |
           static_cast<std::uint32_t>(data[3]);
}

} // namespace

std::array<std::uint8_t, 32> sha256(const std::uint8_t* data, std::size_t size) {
    std::array<std::uint32_t, 8> hash = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };

    Bytes block(64, 0);
    std::size_t offset = 0;
    while (size - offset >= 64) {
        std::memcpy(block.data(), data + offset, 64);
        offset += 64;
        std::array<std::uint32_t, 64> schedule{};
        for (std::size_t i = 0; i < 16; ++i) {
            schedule[i] = load_be32(block.data() + 4 * i);
        }
        for (std::size_t i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr(schedule[i - 15], 7) ^ rotr(schedule[i - 15], 18) ^
                                     (schedule[i - 15] >> 3u);
            const std::uint32_t s1 = rotr(schedule[i - 2], 17) ^ rotr(schedule[i - 2], 19) ^
                                     (schedule[i - 2] >> 10u);
            schedule[i] = schedule[i - 16] + s0 + schedule[i - 7] + s1;
        }
        std::array<std::uint32_t, 8> w = hash;
        for (std::size_t i = 0; i < 64; ++i) {
            const std::uint32_t s1 = rotr(w[4], 6) ^ rotr(w[4], 11) ^ rotr(w[4], 25);
            const std::uint32_t ch = (w[4] & w[5]) ^ ((~w[4]) & w[6]);
            const std::uint32_t temp1 = w[7] + s1 + ch + kSha256K[i] + schedule[i];
            const std::uint32_t s0 = rotr(w[0], 2) ^ rotr(w[0], 13) ^ rotr(w[0], 22);
            const std::uint32_t maj = (w[0] & w[1]) ^ (w[0] & w[2]) ^ (w[1] & w[2]);
            const std::uint32_t temp2 = s0 + maj;
            w[7] = w[6];
            w[6] = w[5];
            w[5] = w[4];
            w[4] = w[3] + temp1;
            w[3] = w[2];
            w[2] = w[1];
            w[1] = w[0];
            w[0] = temp1 + temp2;
        }
        for (std::size_t i = 0; i < 8; ++i) {
            hash[i] += w[i];
        }
    }

    const std::size_t remaining = size - offset;
    std::fill(block.begin(), block.end(), 0);
    if (remaining > 0) {
        std::memcpy(block.data(), data + offset, remaining);
    }
    block[remaining] = 0x80;
    if (remaining >= 56) {
        std::array<std::uint32_t, 64> schedule{};
        for (std::size_t i = 0; i < 16; ++i) {
            schedule[i] = load_be32(block.data() + 4 * i);
        }
        for (std::size_t i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr(schedule[i - 15], 7) ^ rotr(schedule[i - 15], 18) ^
                                     (schedule[i - 15] >> 3u);
            const std::uint32_t s1 = rotr(schedule[i - 2], 17) ^ rotr(schedule[i - 2], 19) ^
                                     (schedule[i - 2] >> 10u);
            schedule[i] = schedule[i - 16] + s0 + schedule[i - 7] + s1;
        }
        std::array<std::uint32_t, 8> w = hash;
        for (std::size_t i = 0; i < 64; ++i) {
            const std::uint32_t s1 = rotr(w[4], 6) ^ rotr(w[4], 11) ^ rotr(w[4], 25);
            const std::uint32_t ch = (w[4] & w[5]) ^ ((~w[4]) & w[6]);
            const std::uint32_t temp1 = w[7] + s1 + ch + kSha256K[i] + schedule[i];
            const std::uint32_t s0 = rotr(w[0], 2) ^ rotr(w[0], 13) ^ rotr(w[0], 22);
            const std::uint32_t maj = (w[0] & w[1]) ^ (w[0] & w[2]) ^ (w[1] & w[2]);
            const std::uint32_t temp2 = s0 + maj;
            w[7] = w[6];
            w[6] = w[5];
            w[5] = w[4];
            w[4] = w[3] + temp1;
            w[3] = w[2];
            w[2] = w[1];
            w[1] = w[0];
            w[0] = temp1 + temp2;
        }
        for (std::size_t i = 0; i < 8; ++i) {
            hash[i] += w[i];
        }
        std::fill(block.begin(), block.end(), 0);
    }

    const std::uint64_t bit_length = static_cast<std::uint64_t>(size) * 8u;
    for (std::size_t i = 0; i < 8; ++i) {
        block[63 - i] = static_cast<std::uint8_t>(bit_length >> (8u * i));
    }

    std::array<std::uint32_t, 64> schedule{};
    for (std::size_t i = 0; i < 16; ++i) {
        schedule[i] = load_be32(block.data() + 4 * i);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t s0 = rotr(schedule[i - 15], 7) ^ rotr(schedule[i - 15], 18) ^
                                 (schedule[i - 15] >> 3u);
        const std::uint32_t s1 = rotr(schedule[i - 2], 17) ^ rotr(schedule[i - 2], 19) ^
                                 (schedule[i - 2] >> 10u);
        schedule[i] = schedule[i - 16] + s0 + schedule[i - 7] + s1;
    }
    std::array<std::uint32_t, 8> w = hash;
    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t s1 = rotr(w[4], 6) ^ rotr(w[4], 11) ^ rotr(w[4], 25);
        const std::uint32_t ch = (w[4] & w[5]) ^ ((~w[4]) & w[6]);
        const std::uint32_t temp1 = w[7] + s1 + ch + kSha256K[i] + schedule[i];
        const std::uint32_t s0 = rotr(w[0], 2) ^ rotr(w[0], 13) ^ rotr(w[0], 22);
        const std::uint32_t maj = (w[0] & w[1]) ^ (w[0] & w[2]) ^ (w[1] & w[2]);
        const std::uint32_t temp2 = s0 + maj;
        w[7] = w[6];
        w[6] = w[5];
        w[5] = w[4];
        w[4] = w[3] + temp1;
        w[3] = w[2];
        w[2] = w[1];
        w[1] = w[0];
        w[0] = temp1 + temp2;
    }
    for (std::size_t i = 0; i < 8; ++i) {
        hash[i] += w[i];
    }

    std::array<std::uint8_t, 32> digest{};
    for (std::size_t i = 0; i < 8; ++i) {
        digest[4 * i] = static_cast<std::uint8_t>(hash[i] >> 24u);
        digest[4 * i + 1] = static_cast<std::uint8_t>(hash[i] >> 16u);
        digest[4 * i + 2] = static_cast<std::uint8_t>(hash[i] >> 8u);
        digest[4 * i + 3] = static_cast<std::uint8_t>(hash[i]);
    }
    return digest;
}

std::array<std::uint8_t, 32> sha256(const Bytes& data) {
    return sha256(data.data(), data.size());
}

Bytes hmac_sha256(const Bytes& key, const std::uint8_t* data, std::size_t size) {
    Bytes normalized = key;
    if (normalized.size() > 64) {
        const auto digest = sha256(normalized);
        normalized.assign(digest.begin(), digest.end());
    }
    normalized.resize(64, 0);

    Bytes inner(64);
    Bytes outer(64);
    for (std::size_t i = 0; i < 64; ++i) {
        inner[i] = static_cast<std::uint8_t>(normalized[i] ^ 0x36u);
        outer[i] = static_cast<std::uint8_t>(normalized[i] ^ 0x5cu);
    }
    for (std::size_t i = 0; i < size; ++i) {
        inner.push_back(data[i]);
    }
    const auto inner_hash = sha256(inner);
    outer.insert(outer.end(), inner_hash.begin(), inner_hash.end());
    const auto outer_hash = sha256(outer);
    return Bytes(outer_hash.begin(), outer_hash.end());
}

Bytes hmac_sha256(const Bytes& key, const Bytes& data) {
    return hmac_sha256(key, data.data(), data.size());
}

Aes128::Aes128(const Bytes& key) {
    if (key.size() != 16) {
        throw std::invalid_argument("AES-128 requires a 16-octet key");
    }
    for (std::size_t i = 0; i < 16; ++i) {
        round_keys_[i] = key[i];
    }

    std::uint8_t rcon = 0x01;
    for (std::size_t word = 4; word < 44; ++word) {
        std::uint8_t temp[4] = {
            round_keys_[4 * (word - 1)],
            round_keys_[4 * (word - 1) + 1],
            round_keys_[4 * (word - 1) + 2],
            round_keys_[4 * (word - 1) + 3]
        };
        if (word % 4 == 0) {
            const std::uint8_t first = temp[0];
            temp[0] = kSbox[temp[1]] ^ rcon;
            temp[1] = kSbox[temp[2]];
            temp[2] = kSbox[temp[3]];
            temp[3] = kSbox[first];
            rcon = xtime(rcon);
        }
        for (std::size_t i = 0; i < 4; ++i) {
            round_keys_[4 * word + i] = static_cast<std::uint8_t>(
                round_keys_[4 * (word - 4) + i] ^ temp[i]);
        }
    }
}

void Aes128::encrypt_block(const std::uint8_t input[16], std::uint8_t output[16]) const {
    std::uint8_t state[16];
    std::memcpy(state, input, sizeof(state));
    add_round_key(state, round_keys_.data());
    for (std::size_t round = 1; round < 10; ++round) {
        sub_bytes(state, kSbox);
        shift_rows(state);
        mix_columns(state);
        add_round_key(state, round_keys_.data() + 16 * round);
    }
    sub_bytes(state, kSbox);
    shift_rows(state);
    add_round_key(state, round_keys_.data() + 160);
    std::memcpy(output, state, sizeof(state));
}

void Aes128::decrypt_block(const std::uint8_t input[16], std::uint8_t output[16]) const {
    std::uint8_t state[16];
    std::memcpy(state, input, sizeof(state));
    add_round_key(state, round_keys_.data() + 160);
    for (std::size_t round = 9; round > 0; --round) {
        inv_shift_rows(state);
        sub_bytes(state, kInvSbox);
        add_round_key(state, round_keys_.data() + 16 * round);
        inv_mix_columns(state);
    }
    inv_shift_rows(state);
    sub_bytes(state, kInvSbox);
    add_round_key(state, round_keys_.data());
    std::memcpy(output, state, sizeof(state));
}

Bytes aes128_cbc_encrypt(const Bytes& key, const Bytes& iv, const Bytes& plaintext) {
    if (iv.size() != 16) {
        throw std::invalid_argument("AES-CBC requires a 16-octet IV");
    }
    Aes128 aes(key);
    Bytes padded = plaintext;
    const std::size_t padding = 16 - (padded.size() % 16);
    padded.insert(padded.end(), padding, static_cast<std::uint8_t>(padding));

    Bytes output(padded.size());
    std::uint8_t chain[16];
    std::memcpy(chain, iv.data(), sizeof(chain));
    for (std::size_t offset = 0; offset < padded.size(); offset += 16) {
        std::uint8_t block[16];
        for (std::size_t i = 0; i < 16; ++i) {
            block[i] = static_cast<std::uint8_t>(padded[offset + i] ^ chain[i]);
        }
        aes.encrypt_block(block, output.data() + offset);
        std::memcpy(chain, output.data() + offset, sizeof(chain));
    }
    return output;
}

Bytes aes128_cbc_decrypt(const Bytes& key, const Bytes& iv, const Bytes& ciphertext) {
    if (iv.size() != 16) {
        throw std::invalid_argument("AES-CBC requires a 16-octet IV");
    }
    if (ciphertext.empty() || ciphertext.size() % 16 != 0) {
        throw std::invalid_argument("AES-CBC ciphertext is not block aligned");
    }
    Aes128 aes(key);
    Bytes output(ciphertext.size());
    std::uint8_t chain[16];
    std::memcpy(chain, iv.data(), sizeof(chain));
    for (std::size_t offset = 0; offset < ciphertext.size(); offset += 16) {
        std::uint8_t block[16];
        aes.decrypt_block(ciphertext.data() + offset, block);
        for (std::size_t i = 0; i < 16; ++i) {
            output[offset + i] = static_cast<std::uint8_t>(block[i] ^ chain[i]);
        }
        std::memcpy(chain, ciphertext.data() + offset, sizeof(chain));
    }

    const std::uint8_t padding = output.back();
    if (padding == 0 || padding > 16) {
        throw std::invalid_argument("invalid AES-CBC padding");
    }
    if (output.size() < padding) {
        throw std::invalid_argument("invalid AES-CBC padding");
    }
    bool valid = true;
    for (std::size_t i = 0; i < padding; ++i) {
        valid &= output[output.size() - 1 - i] == padding;
    }
    if (!valid) {
        throw std::invalid_argument("invalid AES-CBC padding");
    }
    output.resize(output.size() - padding);
    return output;
}

bool constant_time_equal(const Bytes& left, const Bytes& right) {
    return constant_time_equal(left.data(), right.data(), std::min(left.size(), right.size())) &&
           left.size() == right.size();
}

bool constant_time_equal(const std::uint8_t* left, const std::uint8_t* right, std::size_t size) {
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < size; ++i) {
        diff |= static_cast<std::uint8_t>(left[i] ^ right[i]);
    }
    return diff == 0;
}

} // namespace crypto
} // namespace eap_pax
