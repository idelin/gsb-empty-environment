#include "protvirt/aes_gcm.hpp"

#include <cstring>

namespace protvirt {

namespace {

// FIPS-197 AES S-box (forward substitution only).
constexpr uint8_t SBOX[256] = {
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

inline uint8_t xtime(uint8_t value) {
    uint8_t result = static_cast<uint8_t>((value << 1) & 0xFF);
    if ((value & 0x80u) != 0) {
        result = static_cast<uint8_t>(result ^ 0x1b);
    }
    return result;
}

inline uint32_t rot_word(uint32_t word) {
    return (word << 8) | (word >> 24);
}

inline uint32_t sub_word(uint32_t word) {
    return (static_cast<uint32_t>(SBOX[(word >> 24) & 0xff]) << 24) |
           (static_cast<uint32_t>(SBOX[(word >> 16) & 0xff]) << 16) |
           (static_cast<uint32_t>(SBOX[(word >> 8) & 0xff]) << 8) |
           static_cast<uint32_t>(SBOX[word & 0xff]);
}

// GHASH GF(2^128) multiplication in the GCM bit ordering (reduction poly
// 0xE1... after a right shift). Computes Z = X * Y.
void gf128_mul(uint8_t z[16], const uint8_t x[16], const uint8_t y[16]) {
    uint8_t v[16];
    uint8_t result[16] = {0, 0, 0, 0, 0, 0, 0, 0,
                         0, 0, 0, 0, 0, 0, 0, 0};
    std::memcpy(v, x, 16);

    for (int i = 0; i < 16; ++i) {
        for (int bit = 0; bit < 8; ++bit) {
            if ((y[i] & static_cast<uint8_t>(0x80 >> bit)) != 0) {
                for (int j = 0; j < 16; ++j) result[j] ^= v[j];
            }
            uint8_t lsb = static_cast<uint8_t>(v[15] & 1u);
            for (int j = 15; j > 0; --j) {
                v[j] = static_cast<uint8_t>((v[j] >> 1) | ((v[j - 1] & 1u) << 7));
            }
            v[0] >>= 1;
            if (lsb != 0) v[0] ^= 0xe1;
        }
    }
    std::memcpy(z, result, 16);
}

void ghash_feed(uint8_t y[16], ByteSpan data, const uint8_t h[16]) {
    std::array<uint8_t, 16> block{};
    std::size_t offset = 0;
    while (offset + 16 <= data.size()) {
        for (std::size_t i = 0; i < 16; ++i) y[i] ^= data[offset + i];
        gf128_mul(y, y, h);
        offset += 16;
    }
    if (offset < data.size()) {
        block.fill(0);
        std::size_t remaining = data.size() - offset;
        for (std::size_t i = 0; i < remaining; ++i) block[i] = data[offset + i];
        for (std::size_t i = 0; i < 16; ++i) y[i] ^= block[i];
        gf128_mul(y, y, h);
    }
}

void ghash_compute(uint8_t tag[16], const uint8_t h[16], ByteSpan aad,
                   ByteSpan ciphertext) {
    uint8_t y[16] = {0, 0, 0, 0, 0, 0, 0, 0,
                     0, 0, 0, 0, 0, 0, 0, 0};
    ghash_feed(y, aad, h);
    ghash_feed(y, ciphertext, h);

    uint8_t length_block[16];
    be_store64(length_block, static_cast<uint64_t>(aad.size()) * 8ULL);
    be_store64(length_block + 8, static_cast<uint64_t>(ciphertext.size()) * 8ULL);
    for (int i = 0; i < 16; ++i) y[i] ^= length_block[i];
    gf128_mul(y, y, h);
    std::memcpy(tag, y, 16);
}

void increment_counter(uint8_t counter[16]) {
    uint32_t low = be_load32(counter + 12);
    low += 1;
    be_store32(counter + 12, low);
}

void ctr_crypt(const Aes256& aes, const uint8_t j0[16], ByteSpan input,
               ByteBuffer& output) {
    output.resize(input.size());
    uint8_t counter[16];
    std::memcpy(counter, j0, 16);
    increment_counter(counter);  // first data counter = inc32(J0)

    std::size_t offset = 0;
    while (offset < input.size()) {
        uint8_t keystream[AES_BLOCK_SIZE];
        aes.encrypt_block(counter, keystream);
        std::size_t chunk = input.size() - offset;
        if (chunk > AES_BLOCK_SIZE) chunk = AES_BLOCK_SIZE;
        for (std::size_t i = 0; i < chunk; ++i) {
            output[offset + i] = static_cast<uint8_t>(input[offset + i] ^ keystream[i]);
        }
        offset += chunk;
        increment_counter(counter);
    }
}

}  // namespace

Aes256::Aes256(const Aes256KeyBytes& key) {
    for (std::size_t i = 0; i < 8; ++i) {
        round_keys_[i] = be_load32(key.data() + 4 * i);
    }
    for (std::size_t i = 8; i < 60; ++i) {
        uint32_t temp = round_keys_[i - 1];
        if (i % 8 == 0) {
            temp = sub_word(rot_word(temp)) ^
                   (static_cast<uint32_t>(0x01u << (i / 8 - 1)) << 24);
        } else if (i % 8 == 4) {
            temp = sub_word(temp);
        }
        round_keys_[i] = round_keys_[i - 8] ^ temp;
    }
}

void Aes256::encrypt_block(const uint8_t input[AES_BLOCK_SIZE],
                           uint8_t output[AES_BLOCK_SIZE]) const {
    uint8_t state[4][4];
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            state[row][col] = input[4 * col + row];
        }
    }

    auto add_round_key = [&](std::size_t round) {
        uint8_t rk[16];
        for (std::size_t col = 0; col < 4; ++col) {
            be_store32(rk + 4 * col, round_keys_[4 * round + col]);
        }
        for (int col = 0; col < 4; ++col) {
            for (int row = 0; row < 4; ++row) {
                state[row][col] ^= rk[4 * col + row];
            }
        }
    };

    add_round_key(0);

    for (std::size_t round = 1; round <= 13; ++round) {
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                state[row][col] = SBOX[state[row][col]];
            }
        }

        uint8_t shifted[4][4];
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                shifted[row][col] = state[row][(col + row) % 4];
            }
        }
        std::memcpy(state, shifted, sizeof(state));

        for (int col = 0; col < 4; ++col) {
            uint8_t a0 = state[0][col];
            uint8_t a1 = state[1][col];
            uint8_t a2 = state[2][col];
            uint8_t a3 = state[3][col];
            uint8_t temp = static_cast<uint8_t>(a0 ^ a1 ^ a2 ^ a3);

            state[0][col] = static_cast<uint8_t>(
                a0 ^ xtime(static_cast<uint8_t>(a0 ^ a1)) ^ temp);
            state[1][col] = static_cast<uint8_t>(
                a1 ^ xtime(static_cast<uint8_t>(a1 ^ a2)) ^ temp);
            state[2][col] = static_cast<uint8_t>(
                a2 ^ xtime(static_cast<uint8_t>(a2 ^ a3)) ^ temp);
            state[3][col] = static_cast<uint8_t>(
                a3 ^ xtime(static_cast<uint8_t>(a3 ^ a0)) ^ temp);
        }

        add_round_key(round);
    }

    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            state[row][col] = SBOX[state[row][col]];
        }
    }
    uint8_t shifted[4][4];
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            shifted[row][col] = state[row][(col + row) % 4];
        }
    }
    std::memcpy(state, shifted, sizeof(state));
    add_round_key(14);

    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            output[4 * col + row] = state[row][col];
        }
    }
}

Aes256Gcm::Aes256Gcm(const Aes256KeyBytes& key) : aes_(key) {
    const uint8_t zeros[AES_BLOCK_SIZE] = {0};
    aes_.encrypt_block(zeros, h_.data());
}

bool Aes256Gcm::seal(ByteSpan iv, ByteSpan aad, ByteSpan plaintext,
                     GcmSealed& result) const {
    if (iv.size() != GCM_IV_SIZE) return false;

    uint8_t j0[AES_BLOCK_SIZE];
    std::memcpy(j0, iv.data(), GCM_IV_SIZE);
    be_store32(j0 + 12, 1);

    ctr_crypt(aes_, j0, plaintext, result.ciphertext);

    uint8_t s[GCM_TAG_SIZE];
    ghash_compute(s, h_.data(), aad, ByteSpan(result.ciphertext.data(),
                                               result.ciphertext.size()));
    uint8_t tag_base[AES_BLOCK_SIZE];
    aes_.encrypt_block(j0, tag_base);
    for (std::size_t i = 0; i < GCM_TAG_SIZE; ++i) {
        result.tag[i] = static_cast<uint8_t>(s[i] ^ tag_base[i]);
    }
    return true;
}

bool Aes256Gcm::open(ByteSpan iv, ByteSpan aad, ByteSpan ciphertext,
                     const GcmTagBytes& tag, ByteBuffer& plaintext) const {
    if (iv.size() != GCM_IV_SIZE) return false;

    uint8_t j0[AES_BLOCK_SIZE];
    std::memcpy(j0, iv.data(), GCM_IV_SIZE);
    be_store32(j0 + 12, 1);

    uint8_t s[GCM_TAG_SIZE];
    ghash_compute(s, h_.data(), aad, ciphertext);
    uint8_t tag_base[AES_BLOCK_SIZE];
    aes_.encrypt_block(j0, tag_base);

    uint8_t expected[GCM_TAG_SIZE];
    for (std::size_t i = 0; i < GCM_TAG_SIZE; ++i) {
        expected[i] = static_cast<uint8_t>(s[i] ^ tag_base[i]);
    }
    if (!constant_time_equal(expected, tag.data(), GCM_TAG_SIZE)) {
        plaintext.clear();
        return false;
    }

    ctr_crypt(aes_, j0, ciphertext, plaintext);
    return true;
}

}  // namespace protvirt
