#pragma once

// Minimal, self-contained AES-128 + GCM/GMAC implementation used ONLY by the
// unit tests to act as the caller-injected AES-GCM callback. The library
// itself contains no crypto code and has no third-party dependencies.
//
// Validated against NIST SP 800-38D GCM test vectors in the test suite.

#include "dlms/common.hpp"
#include "dlms/crypto.hpp"

#include <algorithm>
#include <cstring>

namespace testcrypto {

class Aes128 {
public:
    explicit Aes128(const dlms::Bytes& key) {
        for (std::size_t i = 0; i < 16; ++i) round_key_[i] = key[i];
        key_expansion();
    }

    // Encrypts one 16-byte block in place (FIPS-197 AES-128 encryption).
    void encrypt_block(std::uint8_t block[16]) const {
        std::uint8_t state[4][4];
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                state[r][c] = block[r + 4 * c];

        add_round_key(state, 0);
        for (int round = 1; round <= 9; ++round) {
            sub_bytes(state);
            shift_rows(state);
            mix_columns(state);
            add_round_key(state, round);
        }
        sub_bytes(state);
        shift_rows(state);
        add_round_key(state, 10);

        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                block[r + 4 * c] = state[r][c];
    }

private:
    static const std::uint8_t kSbox[256];
    std::uint8_t round_key_[176]{};

    static std::uint8_t xtime(std::uint8_t x) {
        return static_cast<std::uint8_t>((x << 1) ^ ((x & 0x80) ? 0x1B : 0x00));
    }

    void key_expansion() {
        static const std::uint8_t kRcon[11] = {
            0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36};
        for (int word = 4; word < 44; ++word) {
            std::uint8_t temp[4] = {
                round_key_[4 * (word - 1) + 0], round_key_[4 * (word - 1) + 1],
                round_key_[4 * (word - 1) + 2], round_key_[4 * (word - 1) + 3]};
            if (word % 4 == 0) {
                std::uint8_t rotated[4] = {temp[1], temp[2], temp[3], temp[0]};
                for (int j = 0; j < 4; ++j) temp[j] = kSbox[rotated[j]];
                temp[0] ^= kRcon[word / 4];
            }
            for (int j = 0; j < 4; ++j) {
                round_key_[4 * word + j] =
                    static_cast<std::uint8_t>(round_key_[4 * (word - 4) + j] ^ temp[j]);
            }
        }
    }

    void add_round_key(std::uint8_t state[4][4], int round) const {
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                state[r][c] ^= round_key_[round * 16 + r + 4 * c];
    }

    static void sub_bytes(std::uint8_t state[4][4]) {
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                state[r][c] = kSbox[state[r][c]];
    }

    static void shift_rows(std::uint8_t state[4][4]) {
        std::uint8_t tmp[4][4];
        std::memcpy(tmp, state, sizeof(tmp));
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                state[r][c] = tmp[r][(c + r) % 4];
    }

    static void mix_columns(std::uint8_t state[4][4]) {
        for (int c = 0; c < 4; ++c) {
            std::uint8_t a0 = state[0][c], a1 = state[1][c];
            std::uint8_t a2 = state[2][c], a3 = state[3][c];
            state[0][c] = static_cast<std::uint8_t>(xtime(a0) ^ (xtime(a1) ^ a1) ^ a2 ^ a3);
            state[1][c] = static_cast<std::uint8_t>(a0 ^ xtime(a1) ^ (xtime(a2) ^ a2) ^ a3);
            state[2][c] = static_cast<std::uint8_t>(a0 ^ a1 ^ xtime(a2) ^ (xtime(a3) ^ a3));
            state[3][c] = static_cast<std::uint8_t>((xtime(a0) ^ a0) ^ a1 ^ a2 ^ xtime(a3));
        }
    }
};

inline const std::uint8_t Aes128::kSbox[256] = {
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

inline void gf128_mul(std::uint8_t x[16], const std::uint8_t y[16]) {
    std::uint8_t z[16]{};
    std::uint8_t v[16];
    std::memcpy(v, y, 16);
    for (int bit = 0; bit < 128; ++bit) {
        if ((x[bit >> 3] >> (7 - (bit & 7))) & 1u) {
            for (int j = 0; j < 16; ++j) z[j] ^= v[j];
        }
        std::uint8_t lsb = static_cast<std::uint8_t>(v[15] & 1u);
        for (int j = 15; j > 0; --j) {
            v[j] = static_cast<std::uint8_t>((v[j] >> 1) | ((v[j - 1] & 1u) << 7));
        }
        v[0] = static_cast<std::uint8_t>(v[0] >> 1);
        if (lsb) v[0] ^= 0xe1;
    }
    std::memcpy(x, z, 16);
}

inline void ghash(const Aes128& aes, const std::uint8_t h[16], dlms::ByteView aad,
                  dlms::ByteView data, std::uint8_t out[16]) {
    std::memset(out, 0, 16);
    auto absorb = [&](dlms::ByteView block_data) {
        std::uint8_t block[16]{};
        std::size_t n = block_data.size() < 16 ? block_data.size() : 16;
        std::memcpy(block, block_data.data(), n);
        for (int i = 0; i < 16; ++i) out[i] ^= block[i];
        gf128_mul(out, h);
    };
    for (std::size_t off = 0; off < aad.size(); off += 16) {
        absorb(aad.sub(off, std::min<std::size_t>(16, aad.size() - off)));
    }
    for (std::size_t off = 0; off < data.size(); off += 16) {
        absorb(data.sub(off, std::min<std::size_t>(16, data.size() - off)));
    }
    std::uint8_t lengths[16]{};
    std::uint64_t aad_bits = static_cast<std::uint64_t>(aad.size()) * 8u;
    std::uint64_t data_bits = static_cast<std::uint64_t>(data.size()) * 8u;
    for (int i = 0; i < 8; ++i) {
        lengths[i] = static_cast<std::uint8_t>((aad_bits >> (56 - 8 * i)) & 0xFF);
        lengths[8 + i] = static_cast<std::uint8_t>((data_bits >> (56 - 8 * i)) & 0xFF);
    }
    for (int i = 0; i < 16; ++i) out[i] ^= lengths[i];
    gf128_mul(out, h);
    (void)aes;
}

inline void inc32_counter(std::uint8_t counter[16]) {
    std::uint32_t value = static_cast<std::uint32_t>(counter[12]) << 24 |
                         static_cast<std::uint32_t>(counter[13]) << 16 |
                         static_cast<std::uint32_t>(counter[14]) << 8 |
                         static_cast<std::uint32_t>(counter[15]);
    ++value;
    counter[12] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
    counter[13] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    counter[14] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    counter[15] = static_cast<std::uint8_t>(value & 0xFF);
}

class AesGcm128 {
public:
    static constexpr std::size_t kTagSize = 12;

    // Seals plaintext with AES-128-GCM. Returns ciphertext; tag_out receives
    // the truncated 12-byte tag. IV must be 12 bytes.
    dlms::Bytes seal(dlms::ByteView key, dlms::ByteView iv, dlms::ByteView aad,
                     dlms::ByteView plaintext, dlms::Bytes& tag_out) const {
        if (key.size() != 16 || iv.size() != 12) return {};
        Aes128 aes(key.to_bytes());

        std::uint8_t h[16]{};
        std::uint8_t zero[16]{};
        std::memcpy(h, zero, 16);
        aes.encrypt_block(h);

        std::uint8_t j0[16]{};
        std::memcpy(j0, iv.data(), 12);
        j0[15] = 1;  // J0 = IV || 0x00000001

        dlms::Bytes ciphertext(plaintext.size());
        std::uint8_t counter[16];
        std::memcpy(counter, j0, 16);
        inc32_counter(counter);  // first data counter = J0 + 1
        for (std::size_t off = 0; off < plaintext.size(); off += 16) {
            std::uint8_t keystream[16];
            std::memcpy(keystream, counter, 16);
            aes.encrypt_block(keystream);
            std::size_t n = std::min<std::size_t>(16, plaintext.size() - off);
            for (std::size_t i = 0; i < n; ++i) {
                ciphertext[off + i] = static_cast<std::uint8_t>(plaintext[off + i] ^ keystream[i]);
            }
            inc32_counter(counter);
        }

        std::uint8_t s[16];
        ghash(aes, h, aad, dlms::ByteView(ciphertext), s);
        std::uint8_t tag_full[16];
        std::memcpy(tag_full, j0, 16);
        aes.encrypt_block(tag_full);
        for (int i = 0; i < 16; ++i) tag_full[i] ^= s[i];
        tag_out.assign(tag_full, tag_full + kTagSize);
        return ciphertext;
    }

    // Verifies a 12-byte tag and decrypts. Returns false on any mismatch.
    bool open(dlms::ByteView key, dlms::ByteView iv, dlms::ByteView aad,
              dlms::ByteView ciphertext, dlms::ByteView tag,
              dlms::Bytes& plaintext) const {
        if (key.size() != 16 || iv.size() != 12 || tag.size() != kTagSize) return false;
        Aes128 aes(key.to_bytes());

        std::uint8_t h[16]{};
        aes.encrypt_block(h);

        std::uint8_t j0[16]{};
        std::memcpy(j0, iv.data(), 12);
        j0[15] = 1;

        std::uint8_t s[16];
        ghash(aes, h, aad, ciphertext, s);
        std::uint8_t expected_full[16];
        std::memcpy(expected_full, j0, 16);
        aes.encrypt_block(expected_full);
        for (int i = 0; i < 16; ++i) expected_full[i] ^= s[i];

        std::uint8_t diff = 0;
        for (std::size_t i = 0; i < kTagSize; ++i) {
            diff = static_cast<std::uint8_t>(diff ^ tag[i] ^ expected_full[i]);
        }
        if (diff != 0) return false;

        plaintext.assign(ciphertext.size(), 0);
        std::uint8_t counter[16];
        std::memcpy(counter, j0, 16);
        inc32_counter(counter);
        for (std::size_t off = 0; off < ciphertext.size(); off += 16) {
            std::uint8_t keystream[16];
            std::memcpy(keystream, counter, 16);
            aes.encrypt_block(keystream);
            std::size_t n = std::min<std::size_t>(16, ciphertext.size() - off);
            for (std::size_t i = 0; i < n; ++i) {
                plaintext[off + i] = static_cast<std::uint8_t>(ciphertext[off + i] ^ keystream[i]);
            }
            inc32_counter(counter);
        }
        return true;
    }

    // Adapter matching dlms::GcmOpenCallback.
    bool operator()(const dlms::GcmRequest& request, dlms::Bytes& plaintext) const {
        return open(request.key, request.iv, request.aad, request.ciphertext,
                    request.tag, plaintext);
    }
};

}  // namespace testcrypto
