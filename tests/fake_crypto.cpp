#include "fake_crypto.hpp"

#include <cstring>

namespace pace_test {

namespace {

// ===========================================================================
// SHA-256 (FIPS 180-4)
// ===========================================================================

std::uint32_t rotr32(std::uint32_t value, unsigned shift) {
    return (value >> shift) | (value << (32 - shift));
}

void sha256_impl(const std::uint8_t* data, std::size_t length,
                 std::uint8_t out[32]) {
    static const std::uint32_t kK[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b,
        0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
        0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7,
        0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
        0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152,
        0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
        0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
        0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
        0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
        0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
        0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

    std::uint32_t hash[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372,
                             0xa54ff53a, 0x510e527f, 0x9b05688c,
                             0x1f83d9ab, 0x5be0cd19};

    std::size_t padding = (length % 64 < 56) ? (56 - length % 64)
                                              : (120 - length % 64);
    std::vector<std::uint8_t> message;
    message.reserve(length + padding + 8);
    message.insert(message.end(), data, data + length);
    message.push_back(0x80);
    message.insert(message.end(), padding - 1, 0x00);
    std::uint64_t bit_length = static_cast<std::uint64_t>(length) * 8;
    for (int i = 7; i >= 0; --i) {
        message.push_back(
            static_cast<std::uint8_t>((bit_length >> (8 * i)) & 0xFF));
    }

    for (std::size_t offset = 0; offset < message.size(); offset += 64) {
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(message[offset + 4 * i])
                    << 24) |
                   (static_cast<std::uint32_t>(message[offset + 4 * i + 1])
                    << 16) |
                   (static_cast<std::uint32_t>(message[offset + 4 * i + 2])
                    << 8) |
                   static_cast<std::uint32_t>(message[offset + 4 * i + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            std::uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^
                               (w[i - 15] >> 3);
            std::uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^
                               (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        std::uint32_t a = hash[0], b = hash[1], c = hash[2], d = hash[3];
        std::uint32_t e = hash[4], f = hash[5], g = hash[6], h = hash[7];
        for (int i = 0; i < 64; ++i) {
            std::uint32_t s1 =
                rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            std::uint32_t chosen = (e & f) ^ (~e & g);
            std::uint32_t t1 = h + s1 + chosen + kK[i] + w[i];
            std::uint32_t s0 =
                rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            std::uint32_t t2 = s0 + majority;
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        hash[0] += a;
        hash[1] += b;
        hash[2] += c;
        hash[3] += d;
        hash[4] += e;
        hash[5] += f;
        hash[6] += g;
        hash[7] += h;
    }

    for (int i = 0; i < 8; ++i) {
        out[4 * i] = static_cast<std::uint8_t>(hash[i] >> 24);
        out[4 * i + 1] = static_cast<std::uint8_t>(hash[i] >> 16);
        out[4 * i + 2] = static_cast<std::uint8_t>(hash[i] >> 8);
        out[4 * i + 3] = static_cast<std::uint8_t>(hash[i]);
    }
}

// ===========================================================================
// AES (FIPS 197)
// ===========================================================================

const std::uint8_t kSbox[256] = {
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

std::uint8_t kInvSbox[256];
bool kInvSboxReady = false;

void init_inv_sbox() {
    for (int i = 0; i < 256; ++i) {
        kInvSbox[kSbox[i]] = static_cast<std::uint8_t>(i);
    }
    kInvSboxReady = true;
}

std::uint8_t gmul(std::uint8_t a, std::uint8_t b) {
    std::uint8_t result = 0;
    for (int i = 0; i < 8; ++i) {
        if (b & 1) {
            result ^= a;
        }
        bool high = (a & 0x80) != 0;
        a = static_cast<std::uint8_t>(a << 1);
        if (high) {
            a ^= 0x1B;
        }
        b >>= 1;
    }
    return result;
}

struct AesKey {
    int rounds = 10;
    std::uint8_t round_keys[240]{};
};

void aes_key_init(const std::uint8_t* key, std::size_t key_length,
                  AesKey& expanded) {
    if (!kInvSboxReady) {
        init_inv_sbox();
    }
    const int nk = static_cast<int>(key_length / 4);
    expanded.rounds = nk + 6;
    std::memcpy(expanded.round_keys, key, key_length);

    static const std::uint8_t rcon[15] = {
        0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40,
        0x80, 0x1b, 0x36, 0x6c, 0xd8, 0xab, 0x4d};

    const int total_words = 4 * (expanded.rounds + 1);
    for (int i = nk; i < total_words; ++i) {
        std::uint8_t temp[4];
        for (int j = 0; j < 4; ++j) {
            temp[j] = expanded.round_keys[(i - 1) * 4 + j];
        }
        if (i % nk == 0) {
            std::uint8_t rotated = temp[0];
            temp[0] = kSbox[temp[1]];
            temp[1] = kSbox[temp[2]];
            temp[2] = kSbox[temp[3]];
            temp[3] = kSbox[rotated];
            temp[0] ^= rcon[i / nk];
        } else if (nk > 6 && i % nk == 4) {
            for (int j = 0; j < 4; ++j) {
                temp[j] = kSbox[temp[j]];
            }
        }
        for (int j = 0; j < 4; ++j) {
            expanded.round_keys[i * 4 + j] =
                expanded.round_keys[(i - nk) * 4 + j] ^ temp[j];
        }
    }
}

void add_round_key(std::uint8_t state[16], const std::uint8_t* key) {
    for (int i = 0; i < 16; ++i) {
        state[i] ^= key[i];
    }
}

void sub_bytes(std::uint8_t state[16]) {
    for (int i = 0; i < 16; ++i) {
        state[i] = kSbox[state[i]];
    }
}

void inv_sub_bytes(std::uint8_t state[16]) {
    for (int i = 0; i < 16; ++i) {
        state[i] = kInvSbox[state[i]];
    }
}

void shift_rows(std::uint8_t state[16]) {
    std::uint8_t original[16];
    std::memcpy(original, state, 16);
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            state[row + 4 * col] =
                original[row + 4 * ((col + row) % 4)];
        }
    }
}

void inv_shift_rows(std::uint8_t state[16]) {
    std::uint8_t original[16];
    std::memcpy(original, state, 16);
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            state[row + 4 * col] =
                original[row + 4 * ((col + 4 - row) % 4)];
        }
    }
}

void mix_columns(std::uint8_t state[16]) {
    for (int col = 0; col < 4; ++col) {
        std::uint8_t* a = state + 4 * col;
        std::uint8_t a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3];
        a[0] = gmul(a0, 2) ^ gmul(a1, 3) ^ a2 ^ a3;
        a[1] = a0 ^ gmul(a1, 2) ^ gmul(a2, 3) ^ a3;
        a[2] = a0 ^ a1 ^ gmul(a2, 2) ^ gmul(a3, 3);
        a[3] = gmul(a0, 3) ^ a1 ^ a2 ^ gmul(a3, 2);
    }
}

void inv_mix_columns(std::uint8_t state[16]) {
    for (int col = 0; col < 4; ++col) {
        std::uint8_t* a = state + 4 * col;
        std::uint8_t a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3];
        a[0] = gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9);
        a[1] = gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13);
        a[2] = gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11);
        a[3] = gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14);
    }
}

void aes_encrypt_block(const AesKey& key, const std::uint8_t input[16],
                       std::uint8_t output[16]) {
    std::uint8_t state[16];
    std::memcpy(state, input, 16);
    add_round_key(state, key.round_keys);
    for (int round = 1; round < key.rounds; ++round) {
        sub_bytes(state);
        shift_rows(state);
        mix_columns(state);
        add_round_key(state, key.round_keys + 16 * round);
    }
    sub_bytes(state);
    shift_rows(state);
    add_round_key(state, key.round_keys + 16 * key.rounds);
    std::memcpy(output, state, 16);
}

void aes_decrypt_block(const AesKey& key, const std::uint8_t input[16],
                       std::uint8_t output[16]) {
    std::uint8_t state[16];
    std::memcpy(state, input, 16);
    add_round_key(state, key.round_keys + 16 * key.rounds);
    for (int round = key.rounds - 1; round >= 1; --round) {
        inv_shift_rows(state);
        inv_sub_bytes(state);
        add_round_key(state, key.round_keys + 16 * round);
        inv_mix_columns(state);
    }
    inv_shift_rows(state);
    inv_sub_bytes(state);
    add_round_key(state, key.round_keys);
    std::memcpy(output, state, 16);
}

void cmac_shift_left(const std::uint8_t input[16], std::uint8_t output[16],
                     bool& overflow) {
    overflow = (input[0] & 0x80) != 0;
    for (int i = 0; i < 16; ++i) {
        std::uint8_t next_carry = (i + 1 < 16) ? (input[i + 1] >> 7) : 0;
        output[i] = static_cast<std::uint8_t>((input[i] << 1) | next_carry);
    }
}

// ===========================================================================
// secp256r1 arithmetic (256-bit limbs, little-endian u64)
// ===========================================================================

struct U256 {
    std::uint64_t d[4] = {0, 0, 0, 0};
};

struct U512 {
    std::uint64_t d[8] = {0, 0, 0, 0, 0, 0, 0, 0};
};

U256 u256_from_be(const std::uint8_t* p, std::size_t n) {
    std::uint8_t be[32] = {};
    std::size_t copy = n < 32 ? n : 32;
    std::memcpy(be + (32 - copy), p + (n - copy), copy);
    U256 value;
    for (int limb = 0; limb < 4; ++limb) {
        std::uint64_t word = 0;
        for (int byte = 0; byte < 8; ++byte) {
            word = (word << 8) | be[24 - limb * 8 + byte];
        }
        value.d[limb] = word;
    }
    return value;
}

void u256_to_be(const U256& value, std::uint8_t out[32]) {
    for (int limb = 0; limb < 4; ++limb) {
        for (int byte = 0; byte < 8; ++byte) {
            out[31 - limb * 8 - byte] =
                static_cast<std::uint8_t>(value.d[limb] >> (8 * byte));
        }
    }
}

U256 u256_from_hex(const char* hex) {
    pace::Bytes bytes = pace::hex_decode(hex);
    return u256_from_be(bytes.data(), bytes.size());
}

int cmp_u256(const U256& a, const U256& b) {
    for (int i = 3; i >= 0; --i) {
        if (a.d[i] != b.d[i]) {
            return a.d[i] < b.d[i] ? -1 : 1;
        }
    }
    return 0;
}

std::uint64_t add_u256(U256& result, const U256& a, const U256& b) {
    std::uint64_t carry = 0;
    for (int i = 0; i < 4; ++i) {
        unsigned __int128 sum =
            static_cast<unsigned __int128>(a.d[i]) + b.d[i] + carry;
        result.d[i] = static_cast<std::uint64_t>(sum);
        carry = static_cast<std::uint64_t>(sum >> 64);
    }
    return carry;
}

std::uint64_t sub_u256(U256& result, const U256& a, const U256& b) {
    std::uint64_t borrow = 0;
    for (int i = 0; i < 4; ++i) {
        std::uint64_t diff = a.d[i] - b.d[i] - borrow;
        std::uint64_t next_borrow =
            (static_cast<unsigned __int128>(b.d[i]) + borrow > a.d[i]) ? 1
                                                                       : 0;
        result.d[i] = diff;
        borrow = next_borrow;
    }
    return borrow;
}

U256 mod_add(const U256& a, const U256& b, const U256& modulus) {
    U256 result;
    std::uint64_t carry = add_u256(result, a, b);
    if (carry != 0 || cmp_u256(result, modulus) >= 0) {
        U256 reduced;
        sub_u256(reduced, result, modulus);
        result = reduced;
    }
    return result;
}

U256 mod_sub(const U256& a, const U256& b, const U256& modulus) {
    U256 result;
    std::uint64_t borrow = sub_u256(result, a, b);
    if (borrow != 0) {
        U256 reduced;
        add_u256(reduced, result, modulus);
        result = reduced;
    }
    return result;
}

bool ge5(const std::uint64_t* a, const std::uint64_t* b) {
    for (int i = 4; i >= 0; --i) {
        if (a[i] != b[i]) {
            return a[i] > b[i];
        }
    }
    return true;
}

void sub5(std::uint64_t a[5], const std::uint64_t b[5]) {
    std::uint64_t borrow = 0;
    for (int i = 0; i < 5; ++i) {
        std::uint64_t diff = a[i] - b[i] - borrow;
        borrow =
            (static_cast<unsigned __int128>(b[i]) + borrow > a[i]) ? 1 : 0;
        a[i] = diff;
    }
}

// Reduce a 512-bit product modulo a 256-bit modulus using base-2^64 long
// division with a Knuth-style quotient estimate and correction.
U256 mod_u512(const U512& product, const U256& modulus) {
    U256 remainder{};
    for (int limb = 7; limb >= 0; --limb) {
        std::uint64_t tmp[5] = {product.d[limb], remainder.d[0],
                                remainder.d[1], remainder.d[2],
                                remainder.d[3]};

        unsigned __int128 estimate =
            (static_cast<unsigned __int128>(tmp[4]) << 64) | tmp[3];
        estimate /= modulus.d[3];
        std::uint64_t quotient;
        if (estimate >= (static_cast<unsigned __int128>(1) << 64)) {
            quotient = UINT64_MAX;  // true quotient digit is at most B-1
        } else {
            quotient = static_cast<std::uint64_t>(estimate);
        }

        while (true) {
            std::uint64_t product_limbs[5] = {0, 0, 0, 0, 0};
            unsigned __int128 carry = 0;
            for (int i = 0; i < 4; ++i) {
                unsigned __int128 current =
                    static_cast<unsigned __int128>(modulus.d[i]) * quotient +
                    carry;
                product_limbs[i] = static_cast<std::uint64_t>(current);
                carry = current >> 64;
            }
            product_limbs[4] = static_cast<std::uint64_t>(carry);

            if (ge5(tmp, product_limbs)) {
                sub5(tmp, product_limbs);
                break;
            }
            --quotient;
        }

        // Safety normalization (the estimator/correction keeps remainder < m).
        std::uint64_t modulus5[5] = {modulus.d[0], modulus.d[1],
                                    modulus.d[2], modulus.d[3], 0};
        while (ge5(tmp, modulus5)) {
            sub5(tmp, modulus5);
        }

        remainder.d[0] = tmp[0];
        remainder.d[1] = tmp[1];
        remainder.d[2] = tmp[2];
        remainder.d[3] = tmp[3];
    }
    return remainder;
}

void multiply_u256(const U256& a, const U256& b, U512& product) {
    for (int i = 0; i < 4; ++i) {
        unsigned __int128 carry = 0;
        for (int j = 0; j < 4; ++j) {
            unsigned __int128 current =
                static_cast<unsigned __int128>(a.d[i]) * b.d[j] +
                product.d[i + j] + carry;
            product.d[i + j] = static_cast<std::uint64_t>(current);
            carry = current >> 64;
        }
        for (int k = i + 4; k < 8; ++k) {
            unsigned __int128 current = product.d[k] + carry;
            product.d[k] = static_cast<std::uint64_t>(current);
            carry = current >> 64;
            if (carry == 0) {
                break;
            }
        }
    }
}

U256 mul_mod(const U256& a, const U256& b, const U256& modulus) {
    U512 product{};
    multiply_u256(a, b, product);
    return mod_u512(product, modulus);
}

U256 pow_mod(U256 base, const U256& exponent, const U256& modulus) {
    U256 result;
    result.d[0] = 1;
    for (int bit = 255; bit >= 0; --bit) {
        result = mul_mod(result, result, modulus);
        if ((exponent.d[bit / 64] >> (bit % 64)) & 1ULL) {
            result = mul_mod(result, base, modulus);
        }
    }
    return result;
}

const U256 kP = u256_from_hex(
    "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff");
const U256 kN = u256_from_hex(
    "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551");
const U256 kB = u256_from_hex(
    "5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b");
const U256 kGx = u256_from_hex(
    "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296");
const U256 kGy = u256_from_hex(
    "4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5");
const U256 kThree{3, 0, 0, 0};
const U256 kA = mod_sub(kP, kThree, kP);  // a = p - 3
const U256 kOne{1, 0, 0, 0};
const U256 kZero{0, 0, 0, 0};
const U256 kTwo{2, 0, 0, 0};

struct JacPoint {
    U256 x;
    U256 y;
    U256 z;
    bool infinity = true;
};

bool on_curve(const U256& x, const U256& y) {
    if (cmp_u256(x, kP) >= 0 || cmp_u256(y, kP) >= 0) {
        return false;
    }
    U256 y2 = mul_mod(y, y, kP);
    U256 x2 = mul_mod(x, x, kP);
    U256 x3 = mul_mod(x2, x, kP);
    U256 ax = mul_mod(kA, x, kP);
    U256 rhs = mod_add(mod_add(x3, ax, kP), kB, kP);
    return cmp_u256(y2, rhs) == 0;
}

JacPoint jac_double(const JacPoint& point) {
    if (point.infinity) {
        return point;
    }
    U256 x = point.x;
    U256 y = point.y;
    U256 z = point.z;

    U256 a_sq = mul_mod(x, x, kP);          // A = X^2
    U256 b_sq = mul_mod(y, y, kP);          // B = Y^2
    U256 c_sq = mul_mod(b_sq, b_sq, kP);    // C = B^2
    U256 d_value = mul_mod(x, b_sq, kP);    // X*B
    d_value = mod_add(d_value, d_value, kP);
    d_value = mod_add(d_value, d_value, kP); // D = 4*X*B

    U256 z_sq = mul_mod(z, z, kP);
    U256 z_fourth = mul_mod(z_sq, z_sq, kP);
    U256 e_value = mod_sub(a_sq, z_fourth, kP);  // 3*(A - Z^4) because a=-3
    e_value = mod_add(mod_add(e_value, e_value, kP), e_value, kP);

    U256 e_sq = mul_mod(e_value, e_value, kP);
    U256 two_d = mod_add(d_value, d_value, kP);
    U256 x3 = mod_sub(e_sq, two_d, kP);

    U256 delta = mod_sub(d_value, x3, kP);
    U256 y3 = mul_mod(e_value, delta, kP);
    U256 c8 = c_sq;
    c8 = mod_add(c8, c8, kP);
    c8 = mod_add(c8, c8, kP);
    c8 = mod_add(c8, c8, kP);  // 8*C
    y3 = mod_sub(y3, c8, kP);

    U256 z3 = mul_mod(y, z, kP);
    z3 = mod_add(z3, z3, kP);

    return JacPoint{x3, y3, z3, false};
}

JacPoint jac_add(const JacPoint& first, const JacPoint& second) {
    if (first.infinity) {
        return second;
    }
    if (second.infinity) {
        return first;
    }
    U256 z1z1 = mul_mod(first.z, first.z, kP);
    U256 z2z2 = mul_mod(second.z, second.z, kP);
    U256 u1 = mul_mod(first.x, z2z2, kP);
    U256 u2 = mul_mod(second.x, z1z1, kP);
    U256 s1 = mul_mod(first.y, mul_mod(z2z2, second.z, kP), kP);
    U256 s2 = mul_mod(second.y, mul_mod(z1z1, first.z, kP), kP);

    U256 h = mod_sub(u2, u1, kP);
    U256 r = mod_sub(s2, s1, kP);

    if (cmp_u256(h, kZero) == 0) {
        if (cmp_u256(r, kZero) == 0) {
            return jac_double(first);
        }
        return JacPoint{kZero, kZero, kOne, true};
    }

    U256 h_sq = mul_mod(h, h, kP);
    U256 h_cu = mul_mod(h_sq, h, kP);
    U256 v = mul_mod(u1, h_sq, kP);
    U256 r_sq = mul_mod(r, r, kP);

    U256 x3 = mod_sub(r_sq, h_cu, kP);
    x3 = mod_sub(x3, mod_add(v, v, kP), kP);
    U256 y3 = mul_mod(r, mod_sub(v, x3, kP), kP);
    y3 = mod_sub(y3, mul_mod(s1, h_cu, kP), kP);
    U256 z3 = mul_mod(first.z, mul_mod(second.z, h, kP), kP);
    return JacPoint{x3, y3, z3, false};
}

pace::Bytes encode_point(const U256& x, const U256& y) {
    pace::Bytes encoded(65);
    encoded[0] = 0x04;
    u256_to_be(x, encoded.data() + 1);
    u256_to_be(y, encoded.data() + 33);
    return encoded;
}

bool decode_point(const std::uint8_t* point, std::size_t length, U256& x,
                  U256& y) {
    if (length != 65 || point[0] != 0x04) {
        return false;
    }
    x = u256_from_be(point + 1, 32);
    y = u256_from_be(point + 33, 32);
    return true;
}

pace::Bytes scalar_multiply(const std::uint8_t* scalar_bytes,
                            std::size_t scalar_length, const U256& base_x,
                            const U256& base_y) {
    U256 scalar = u256_from_be(scalar_bytes, scalar_length);
    scalar = mod_u512(U512{scalar.d[0], scalar.d[1], scalar.d[2],
                           scalar.d[3], 0, 0, 0, 0},
                      kN);
    if (cmp_u256(scalar, kZero) == 0) {
        return pace::Bytes();
    }

    JacPoint result{kZero, kZero, kOne, true};
    JacPoint base{base_x, base_y, kOne, false};
    for (int bit = 255; bit >= 0; --bit) {
        result = jac_double(result);
        if ((scalar.d[bit / 64] >> (bit % 64)) & 1ULL) {
            result = jac_add(result, base);
        }
    }
    if (result.infinity || cmp_u256(result.z, kZero) == 0) {
        return pace::Bytes();
    }
    U256 z_inverse = pow_mod(result.z, mod_sub(kP, kTwo, kP), kP);
    U256 z_sq = mul_mod(z_inverse, z_inverse, kP);
    U256 z_cu = mul_mod(z_sq, z_inverse, kP);
    U256 x = mul_mod(result.x, z_sq, kP);
    U256 y = mul_mod(result.y, z_cu, kP);
    return encode_point(x, y);
}

pace::Bytes affine_add(const std::uint8_t* a, std::size_t a_length,
                       const std::uint8_t* b, std::size_t b_length) {
    if (a_length == 0) {
        return pace::Bytes(b, b + b_length);
    }
    if (b_length == 0) {
        return pace::Bytes(a, a + a_length);
    }
    U256 x1, y1, x2, y2;
    if (!decode_point(a, a_length, x1, y1) ||
        !decode_point(b, b_length, x2, y2)) {
        return pace::Bytes();
    }

    U256 lambda;
    if (cmp_u256(x1, x2) == 0) {
        if (cmp_u256(y1, y2) != 0) {
            return pace::Bytes();  // P + (-P) = infinity
        }
        U256 x_sq = mul_mod(x1, x1, kP);
        U256 numerator = mod_add(mod_add(x_sq, x_sq, kP), x_sq, kP);
        numerator = mod_add(numerator, kA, kP);  // 3x^2 + a
        U256 denominator = mod_add(y1, y1, kP); // 2y
        if (cmp_u256(denominator, kZero) == 0) {
            return pace::Bytes();
        }
        lambda = mul_mod(numerator,
                         pow_mod(denominator, mod_sub(kP, kTwo, kP), kP), kP);
    } else {
        U256 numerator = mod_sub(y2, y1, kP);
        U256 denominator = mod_sub(x2, x1, kP);
        if (cmp_u256(denominator, kZero) == 0) {
            return pace::Bytes();
        }
        lambda = mul_mod(numerator,
                         pow_mod(denominator, mod_sub(kP, kTwo, kP), kP), kP);
    }

    U256 lambda_sq = mul_mod(lambda, lambda, kP);
    U256 x3 = mod_sub(mod_sub(lambda_sq, x1, kP), x2, kP);
    U256 y3 = mul_mod(lambda, mod_sub(x1, x3, kP), kP);
    y3 = mod_sub(y3, y1, kP);
    return encode_point(x3, y3);
}

// Callback trampolines
bool tramp_sha256(const std::uint8_t* data, std::size_t length,
                  std::uint8_t out[32], void* user) {
    static_cast<TestCrypto*>(user)->sha256(data, length, out);
    return true;
}

bool tramp_aes_enc(const std::uint8_t* key, std::size_t key_length,
                   const std::uint8_t iv[16], const std::uint8_t* input,
                   std::size_t length, std::uint8_t* output, void* user) {
    return static_cast<TestCrypto*>(user)->aes_cbc_encrypt(
        key, key_length, iv, input, length, output);
}

bool tramp_aes_dec(const std::uint8_t* key, std::size_t key_length,
                   const std::uint8_t iv[16], const std::uint8_t* input,
                   std::size_t length, std::uint8_t* output, void* user) {
    return static_cast<TestCrypto*>(user)->aes_cbc_decrypt(
        key, key_length, iv, input, length, output);
}

bool tramp_cmac(const std::uint8_t* key, std::size_t key_length,
                const std::uint8_t* message, std::size_t message_length,
                std::uint8_t out[16], void* user) {
    static_cast<TestCrypto*>(user)->cmac(key, key_length, message,
                                         message_length, out);
    return true;
}

bool tramp_random(std::uint8_t* output, std::size_t length, void* user) {
    static_cast<TestCrypto*>(user)->random_bytes(output, length);
    return true;
}

bool tramp_point_check(const std::uint8_t* point, std::size_t length,
                       void* user) {
    return static_cast<TestCrypto*>(user)->point_check(point, length);
}

bool tramp_point_mul(const std::uint8_t* scalar, std::size_t scalar_length,
                     const std::uint8_t* base, std::size_t base_length,
                     std::uint8_t* output, std::size_t capacity,
                     std::size_t* output_length, void* user) {
    return static_cast<TestCrypto*>(user)->point_mul(
        scalar, scalar_length, base, base_length, output, capacity,
        output_length);
}

bool tramp_point_add(const std::uint8_t* a, std::size_t a_length,
                     const std::uint8_t* b, std::size_t b_length,
                     std::uint8_t* output, std::size_t capacity,
                     std::size_t* output_length, void* user) {
    return static_cast<TestCrypto*>(user)->point_add(
        a, a_length, b, b_length, output, capacity, output_length);
}

}  // namespace

// ===========================================================================
// TestCrypto method implementations
// ===========================================================================

TestCrypto::TestCrypto() : rng_state_(0x9e3779b97f4a7c15ULL) {
    if (!kInvSboxReady) {
        init_inv_sbox();
    }
}

pace::CryptoCallbacks TestCrypto::callbacks() {
    pace::CryptoCallbacks callbacks{};
    callbacks.user = this;
    callbacks.sha256 = &tramp_sha256;
    callbacks.aes_cbc_encrypt = &tramp_aes_enc;
    callbacks.aes_cbc_decrypt = &tramp_aes_dec;
    callbacks.cmac = &tramp_cmac;
    callbacks.random_bytes = &tramp_random;
    callbacks.point_check = &tramp_point_check;
    callbacks.point_mul = &tramp_point_mul;
    callbacks.point_add = &tramp_point_add;
    return callbacks;
}

void TestCrypto::sha256(const std::uint8_t* data, std::size_t length,
                        std::uint8_t out[32]) {
    sha256_impl(data, length, out);
}

bool TestCrypto::aes_cbc_encrypt(const std::uint8_t* key,
                                  std::size_t key_length,
                                  const std::uint8_t iv[16],
                                  const std::uint8_t* input,
                                  std::size_t length,
                                  std::uint8_t* output) {
    if ((key_length != 16 && key_length != 24 && key_length != 32) ||
        length == 0 || (length % 16) != 0) {
        return false;
    }
    AesKey expanded;
    aes_key_init(key, key_length, expanded);
    std::uint8_t previous[16];
    std::memcpy(previous, iv, 16);
    for (std::size_t offset = 0; offset < length; offset += 16) {
        std::uint8_t block[16];
        for (int i = 0; i < 16; ++i) {
            block[i] = input[offset + i] ^ previous[i];
        }
        aes_encrypt_block(expanded, block, output + offset);
        std::memcpy(previous, output + offset, 16);
    }
    return true;
}

bool TestCrypto::aes_cbc_decrypt(const std::uint8_t* key,
                                  std::size_t key_length,
                                  const std::uint8_t iv[16],
                                  const std::uint8_t* input,
                                  std::size_t length,
                                  std::uint8_t* output) {
    if ((key_length != 16 && key_length != 24 && key_length != 32) ||
        length == 0 || (length % 16) != 0) {
        return false;
    }
    AesKey expanded;
    aes_key_init(key, key_length, expanded);
    std::uint8_t previous[16];
    std::memcpy(previous, iv, 16);
    for (std::size_t offset = 0; offset < length; offset += 16) {
        std::uint8_t decrypted[16];
        aes_decrypt_block(expanded, input + offset, decrypted);
        for (int i = 0; i < 16; ++i) {
            output[offset + i] = decrypted[i] ^ previous[i];
        }
        std::memcpy(previous, input + offset, 16);
    }
    return true;
}

void TestCrypto::cmac(const std::uint8_t* key, std::size_t key_length,
                      const std::uint8_t* message, std::size_t message_length,
                      std::uint8_t out[16]) {
    AesKey expanded;
    aes_key_init(key, key_length, expanded);

    std::uint8_t zero_block[16] = {};
    std::uint8_t l_block[16];
    aes_encrypt_block(expanded, zero_block, l_block);

    bool overflow = false;
    std::uint8_t k1[16];
    cmac_shift_left(l_block, k1, overflow);
    if (overflow) {
        k1[15] ^= 0x87;
    }
    std::uint8_t k2[16];
    cmac_shift_left(k1, k2, overflow);
    if (overflow) {
        k2[15] ^= 0x87;
    }

    std::size_t full_blocks = message_length / 16;
    std::size_t remainder = message_length % 16;
    std::size_t raw_blocks = (remainder == 0 && message_length > 0)
                                 ? full_blocks - 1
                                 : full_blocks;

    std::uint8_t chain[16] = {};
    for (std::size_t block = 0; block < raw_blocks; ++block) {
        for (int i = 0; i < 16; ++i) {
            chain[i] ^= message[block * 16 + i];
        }
        aes_encrypt_block(expanded, chain, chain);
    }

    std::uint8_t final_block[16] = {};
    if (remainder == 0 && message_length > 0) {
        const std::uint8_t* last = message + (full_blocks - 1) * 16;
        for (int i = 0; i < 16; ++i) {
            final_block[i] = last[i] ^ k1[i];
        }
    } else {
        const std::uint8_t* partial = message + full_blocks * 16;
        for (std::size_t i = 0; i < remainder; ++i) {
            final_block[i] = partial[i];
        }
        final_block[remainder] = 0x80;
        for (int i = 0; i < 16; ++i) {
            final_block[i] ^= k2[i];
        }
    }

    for (int i = 0; i < 16; ++i) {
        chain[i] ^= final_block[i];
    }
    aes_encrypt_block(expanded, chain, out);
}

void TestCrypto::random_bytes(std::uint8_t* output, std::size_t length) {
    if (script_index_ < scripted_chunks_.size() &&
        scripted_chunks_[script_index_].size() == length) {
        const pace::Bytes& chunk = scripted_chunks_[script_index_];
        std::memcpy(output, chunk.data(), length);
        ++script_index_;
        return;
    }
    for (std::size_t i = 0; i < length; ++i) {
        if ((i & 7) == 0) {
            std::uint64_t x = rng_state_;
            x ^= x >> 12;
            x ^= x << 25;
            x ^= x >> 27;
            rng_state_ = x;
            std::uint64_t value = x * 0x2545F4914F6CDD1DULL;
            for (int byte = 0; byte < 8 && i + byte < length; ++byte) {
                output[i + byte] =
                    static_cast<std::uint8_t>(value >> (8 * byte));
            }
        }
    }
}

void TestCrypto::queue_scripted_random(pace::Bytes chunk) {
    scripted_chunks_.push_back(std::move(chunk));
}

void TestCrypto::reset_rng(std::uint64_t seed) {
    rng_state_ = seed;
    scripted_chunks_.clear();
    script_index_ = 0;
}

pace::Bytes TestCrypto::generator_point() {
    return encode_point(kGx, kGy);
}

bool TestCrypto::point_check(const std::uint8_t* point, std::size_t length) {
    U256 x, y;
    if (!decode_point(point, length, x, y)) {
        return false;
    }
    return on_curve(x, y);
}

bool TestCrypto::point_mul(const std::uint8_t* scalar,
                            std::size_t scalar_length,
                            const std::uint8_t* base, std::size_t base_length,
                            std::uint8_t* output, std::size_t capacity,
                            std::size_t* output_length) {
    if (scalar == nullptr || scalar_length == 0) {
        return false;
    }
    U256 base_x = kGx;
    U256 base_y = kGy;
    if (base_length != 0) {
        if (!decode_point(base, base_length, base_x, base_y)) {
            return false;
        }
        if (!on_curve(base_x, base_y)) {
            return false;
        }
    }
    pace::Bytes result = scalar_multiply(scalar, scalar_length, base_x, base_y);
    if (result.size() > capacity) {
        return false;
    }
    std::memcpy(output, result.data(), result.size());
    if (output_length != nullptr) {
        *output_length = result.size();
    }
    return true;
}

bool TestCrypto::point_add(const std::uint8_t* a, std::size_t a_length,
                            const std::uint8_t* b, std::size_t b_length,
                            std::uint8_t* output, std::size_t capacity,
                            std::size_t* output_length) {
    pace::Bytes result = affine_add(a, a_length, b, b_length);
    if (result.size() > capacity) {
        return false;
    }
    std::memcpy(output, result.data(), result.size());
    if (output_length != nullptr) {
        *output_length = result.size();
    }
    return true;
}

pace::Bytes TestCrypto::multiply(const pace::Bytes& scalar,
                                 const pace::Bytes& base) {
    std::uint8_t buffer[256];
    std::size_t length = 0;
    bool ok = point_mul(scalar.data(), scalar.size(), base.data(), base.size(),
                        buffer, sizeof(buffer), &length);
    if (!ok) {
        return pace::Bytes();
    }
    return pace::Bytes(buffer, buffer + length);
}

pace::Bytes TestCrypto::add_points(const pace::Bytes& a,
                                   const pace::Bytes& b) {
    std::uint8_t buffer[256];
    std::size_t length = 0;
    bool ok = point_add(a.data(), a.size(), b.data(), b.size(), buffer,
                        sizeof(buffer), &length);
    if (!ok) {
        return pace::Bytes();
    }
    return pace::Bytes(buffer, buffer + length);
}

pace::Bytes TestCrypto::random_scalar32() {
    pace::Bytes scalar(32);
    random_bytes(scalar.data(), scalar.size());
    return scalar;
}

}  // namespace pace_test
