#include "reference_crypto.h"

#include <cstring>

namespace testcrypto {
namespace {

std::uint32_t read_le32(const std::uint8_t* data) {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           (static_cast<std::uint32_t>(data[2]) << 16U) |
           (static_cast<std::uint32_t>(data[3]) << 24U);
}

std::uint32_t read_be32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint64_t read_be64(const std::uint8_t* data) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value = (value << 8U) | data[i];
    }
    return value;
}

void write_le32(std::uint8_t* data, std::uint32_t value) {
    data[0] = static_cast<std::uint8_t>(value & 0xFFU);
    data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data[2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    data[3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

void write_be32(std::uint8_t* data, std::uint32_t value) {
    data[0] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
    data[1] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    data[2] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data[3] = static_cast<std::uint8_t>(value & 0xFFU);
}

void write_be64(std::uint8_t* data, std::uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i) {
        data[i] =
            static_cast<std::uint8_t>((value >> (56U - i * 8U)) & 0xFFU);
    }
}

std::uint32_t rotate_left(std::uint32_t value, unsigned count) {
    return (value << count) | (value >> (32U - count));
}

std::uint32_t md4_f(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    return (x & y) | (~x & z);
}

std::uint32_t md4_g(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    return (x & y) | (x & z) | (y & z);
}

std::uint32_t md4_h(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    return x ^ y ^ z;
}

std::uint32_t rotl28(std::uint32_t value, unsigned count) {
    const std::uint32_t mask = 0x0FFFFFFFU;
    value &= mask;
    return ((value << count) | (value >> (28U - count))) & mask;
}

std::uint64_t permute(std::uint64_t input, const int* table, int output_bits,
                      int input_bits) {
    std::uint64_t output = 0;
    for (int i = 0; i < output_bits; ++i) {
        const int position = table[i];
        const std::uint64_t bit =
            (input >> static_cast<unsigned>(input_bits - position)) & 1U;
        output = (output << 1U) | bit;
    }
    return output;
}

const int kPc1[56] = {
    57, 49, 41, 33, 25, 17, 9,  1,  58, 50, 42, 34, 26, 18,
    10, 2,  59, 51, 43, 35, 27, 19, 11, 3,  60, 52, 44, 36,
    63, 55, 47, 39, 31, 23, 15, 7,  62, 54, 46, 38, 30, 22,
    14, 6,  61, 53, 45, 37, 29, 21, 13, 5,  28, 20, 12, 4,
};

const int kPc2[48] = {
    14, 17, 11, 24, 1,  5,  3,  28, 15, 6,  21, 10, 23, 19, 12, 4,
    26, 8,  16, 7,  27, 20, 13, 2,  41, 52, 31, 37, 47, 55, 30, 40,
    51, 45, 33, 48, 44, 49, 39, 56, 34, 53, 46, 42, 50, 36, 29, 32,
};

const int kShifts[16] = {1, 1, 2, 2, 2, 2, 2, 2,
                         1, 2, 2, 2, 2, 2, 2, 1};

const int kIp[64] = {
    58, 50, 42, 34, 26, 18, 10, 2, 60, 52, 44, 36, 28, 20, 12, 4,
    62, 54, 46, 38, 30, 22, 14, 6, 64, 56, 48, 40, 32, 24, 16, 8,
    57, 49, 41, 33, 25, 17, 9,  1, 59, 51, 43, 35, 27, 19, 11, 3,
    61, 53, 45, 37, 29, 21, 13, 5, 63, 55, 47, 39, 31, 23, 15, 7,
};

const int kFinalPermutation[64] = {
    40, 8, 48, 16, 56, 24, 64, 32, 39, 7, 47, 15, 55, 23, 63, 31,
    38, 6, 46, 14, 54, 22, 62, 30, 37, 5, 45, 13, 53, 21, 61, 29,
    36, 4, 44, 12, 52, 20, 60, 28, 35, 3, 43, 11, 51, 19, 59, 27,
    34, 2, 42, 10, 50, 18, 58, 26, 33, 1, 41, 9,  49, 17, 57, 25,
};

const int kExpansion[48] = {
    32, 1,  2,  3,  4,  5,  4,  5,  6,  7,  8,  9,
    8,  9,  10, 11, 12, 13, 12, 13, 14, 15, 16, 17,
    16, 17, 18, 19, 20, 21, 20, 21, 22, 23, 24, 25,
    24, 25, 26, 27, 28, 29, 28, 29, 30, 31, 32, 1,
};

const int kP[32] = {
    16, 7, 20, 21, 29, 12, 28, 17, 1,  15, 23, 26, 5,  18, 31, 10,
    2,  8, 24, 14, 32, 27, 3,  9,  19, 13, 30, 6,  22, 11, 4,  25,
};

const std::uint8_t kSBoxes[8][64] = {
    {
        14, 4,  13, 1, 2,  15, 11, 8,  3,  10, 6,  12, 5,  9,  0, 7,
        0,  15, 7,  4, 14, 2,  13, 1,  10, 6,  12, 11, 9,  5,  3, 8,
        4,  1,  14, 8, 13, 6,  2,  11, 15, 12, 9,  7,  3,  10, 5, 0,
        15, 12, 8,  2, 4,  9,  1,  7,  5,  11, 3,  14, 10, 0,  6, 13,
    },
    {
        15, 1, 8, 14, 6, 11, 3, 4, 9, 7, 2, 13, 12, 0, 5, 10,
        3, 13, 4, 7, 15, 2, 8, 14, 12, 0, 1, 10, 6, 9, 11, 5,
        0, 14, 7, 11, 10, 4, 13, 1, 5, 8, 12, 6, 9, 3, 2, 15,
        13, 8, 10, 1, 3, 15, 4, 2, 11, 6, 7, 12, 0, 5, 14, 9,
    },
    {
        10, 0, 9, 14, 6, 3, 15, 5, 1, 13, 12, 7, 11, 4, 2, 8,
        13, 7, 0, 9, 3, 4, 6, 10, 2, 8, 5, 14, 12, 11, 15, 1,
        13, 6, 4, 9, 8, 15, 3, 0, 11, 1, 2, 12, 5, 10, 14, 7,
        1, 10, 13, 0, 6, 9, 8, 7, 4, 15, 14, 3, 11, 5, 2, 12,
    },
    {
        7,  13, 14, 3, 0,  6,  9,  10, 1, 2, 8, 5,  11, 12, 4, 15,
        13, 8,  11, 5, 6,  15, 0,  3,  4, 7, 2, 12, 1,  10, 14, 9,
        10, 6,  9,  0, 12, 11, 7,  13, 15, 1, 3, 14, 5,  2,  8, 4,
        3,  15, 0, 6, 10, 1,  13, 8,  9, 4, 5, 11, 12, 7,  2, 14,
    },
    {
        2,  12, 4, 1,  7,  10, 11, 6,  8, 5,  3, 15, 13, 0, 14, 9,
        14, 11, 2, 12, 4,  7,  13, 1,  5, 0,  15, 10, 3,  9, 8,  6,
        4,  2,  1, 11, 10, 13, 7,  8,  15, 9,  12, 5,  6,  3, 0,  14,
        11, 8,  12, 7, 1,  14, 2,  13, 6, 15, 0, 9,  10, 4, 5,  3,
    },
    {
        12, 1,  10, 15, 9, 2, 6,  8,  0,  13, 3, 4, 14, 7,  5, 11,
        10, 15, 4,  2,  7, 12, 9,  5,  6,  1,  13, 14, 0, 11, 3, 8,
        9,  14, 15, 5,  2, 8,  12, 3,  7,  0,  4, 10, 1,  13, 11, 6,
        4,  3,  2,  12, 9, 5,  15, 10, 11, 14, 1, 7,  6,  0,  8, 13,
    },
    {
        4,  11, 2,  14, 15, 0, 8,  13, 3, 12, 9, 7,  5, 10, 6, 1,
        13, 0,  11, 7,  4,  9, 1,  10, 14, 3, 5, 12, 2, 15, 8, 6,
        1,  4,  11, 13, 12, 3, 7,  14, 10, 15, 6, 8,  0, 5,  9, 2,
        6,  11, 13, 8,  1,  4, 10, 7,  9, 5, 0, 15, 14, 2,  3, 12,
    },
    {
        13, 2,  8,  4, 6,  15, 11, 1,  10, 9,  3, 14, 5,  0,  12, 7,
        1,  15, 13, 8, 10, 3,  7,  4,  12, 5,  6, 11, 0,  14, 9,  2,
        7,  11, 4,  1, 9,  12, 14, 2,  0,  6,  10, 13, 15, 3,  5,  8,
        2,  1,  14, 7, 4,  10, 8,  13, 15, 12, 9, 0,  3,  5,  6,  11,
    },
};

std::uint32_t des_f(std::uint32_t right, std::uint64_t subkey) {
    const std::uint64_t expanded = permute(right, kExpansion, 48, 32);
    const std::uint64_t mixed = expanded ^ subkey;
    std::uint32_t substituted = 0;
    for (int box = 0; box < 8; ++box) {
        const std::uint8_t six =
            static_cast<std::uint8_t>((mixed >> (42 - box * 6)) & 0x3FU);
        const int row = ((six & 0x20U) >> 4U) | (six & 1U);
        const int column = (six >> 1U) & 0x0FU;
        substituted = (substituted << 4U) |
                      kSBoxes[box][row * 16 + column];
    }
    return static_cast<std::uint32_t>(permute(substituted, kP, 32, 32));
}

}  // namespace

std::array<std::uint8_t, 16> md4(const std::uint8_t* input,
                                 std::size_t input_size) {
    std::uint32_t a = 0x67452301U;
    std::uint32_t b = 0xEFCDAB89U;
    std::uint32_t c = 0x98BADCFEU;
    std::uint32_t d = 0x10325476U;

    const std::size_t padded_size = ((input_size + 9 + 63) / 64) * 64;
    std::vector<std::uint8_t> padded(padded_size, 0);
    if (input_size != 0) {
        std::memcpy(padded.data(), input, input_size);
    }
    padded[input_size] = 0x80;
    write_le32(padded.data() + padded_size - 8,
               static_cast<std::uint32_t>(input_size * 8U));
    write_le32(padded.data() + padded_size - 4,
               static_cast<std::uint32_t>(
                   (static_cast<std::uint64_t>(input_size) * 8U) >> 32U));

    for (std::size_t block = 0; block < padded_size; block += 64) {
        std::uint32_t x[16]{};
        for (std::size_t i = 0; i < 16; ++i) {
            x[i] = read_le32(padded.data() + block + i * 4);
        }

        std::uint32_t aa = a;
        std::uint32_t bb = b;
        std::uint32_t cc = c;
        std::uint32_t dd = d;

        auto step = [](std::uint32_t value, std::uint32_t function,
                       std::uint32_t constant_x,
                       std::uint32_t word, unsigned shift) {
            return rotate_left(value + function + constant_x + word, shift);
        };

        auto r1 = [&](std::uint32_t& target, std::uint32_t x1,
                      std::uint32_t x2, std::uint32_t x3, unsigned shift,
                      std::uint32_t word) {
            target = step(target, md4_f(x1, x2, x3), 0, word, shift);
        };

        r1(a, b, c, d, 3, x[0]);
        r1(d, a, b, c, 7, x[1]);
        r1(c, d, a, b, 11, x[2]);
        r1(b, c, d, a, 19, x[3]);
        r1(a, b, c, d, 3, x[4]);
        r1(d, a, b, c, 7, x[5]);
        r1(c, d, a, b, 11, x[6]);
        r1(b, c, d, a, 19, x[7]);
        r1(a, b, c, d, 3, x[8]);
        r1(d, a, b, c, 7, x[9]);
        r1(c, d, a, b, 11, x[10]);
        r1(b, c, d, a, 19, x[11]);
        r1(a, b, c, d, 3, x[12]);
        r1(d, a, b, c, 7, x[13]);
        r1(c, d, a, b, 11, x[14]);
        r1(b, c, d, a, 19, x[15]);

        auto r2 = [&](std::uint32_t& target, std::uint32_t x1,
                      std::uint32_t x2, std::uint32_t x3, unsigned shift,
                      std::uint32_t word) {
            target = step(target, md4_g(x1, x2, x3), 0x5A827999U, word, shift);
        };

        r2(a, b, c, d, 3, x[0]);
        r2(d, a, b, c, 5, x[4]);
        r2(c, d, a, b, 9, x[8]);
        r2(b, c, d, a, 13, x[12]);
        r2(a, b, c, d, 3, x[1]);
        r2(d, a, b, c, 5, x[5]);
        r2(c, d, a, b, 9, x[9]);
        r2(b, c, d, a, 13, x[13]);
        r2(a, b, c, d, 3, x[2]);
        r2(d, a, b, c, 5, x[6]);
        r2(c, d, a, b, 9, x[10]);
        r2(b, c, d, a, 13, x[14]);
        r2(a, b, c, d, 3, x[3]);
        r2(d, a, b, c, 5, x[7]);
        r2(c, d, a, b, 9, x[11]);
        r2(b, c, d, a, 13, x[15]);

        auto r3 = [&](std::uint32_t& target, std::uint32_t x1,
                      std::uint32_t x2, std::uint32_t x3, unsigned shift,
                      std::uint32_t word) {
            target = step(target, md4_h(x1, x2, x3), 0x6ED9EBA1U, word, shift);
        };

        r3(a, b, c, d, 3, x[0]);
        r3(d, a, b, c, 9, x[8]);
        r3(c, d, a, b, 11, x[4]);
        r3(b, c, d, a, 15, x[12]);
        r3(a, b, c, d, 3, x[2]);
        r3(d, a, b, c, 9, x[10]);
        r3(c, d, a, b, 11, x[6]);
        r3(b, c, d, a, 15, x[14]);
        r3(a, b, c, d, 3, x[1]);
        r3(d, a, b, c, 9, x[9]);
        r3(c, d, a, b, 11, x[5]);
        r3(b, c, d, a, 15, x[13]);
        r3(a, b, c, d, 3, x[3]);
        r3(d, a, b, c, 9, x[11]);
        r3(c, d, a, b, 11, x[7]);
        r3(b, c, d, a, 15, x[15]);

        a += aa;
        b += bb;
        c += cc;
        d += dd;
    }

    std::array<std::uint8_t, 16> output{};
    write_le32(output.data(), a);
    write_le32(output.data() + 4, b);
    write_le32(output.data() + 8, c);
    write_le32(output.data() + 12, d);
    return output;
}

std::array<std::uint8_t, 20> sha1(const std::uint8_t* input,
                                  std::size_t input_size) {
    std::uint32_t h0 = 0x67452301U;
    std::uint32_t h1 = 0xEFCDAB89U;
    std::uint32_t h2 = 0x98BADCFEU;
    std::uint32_t h3 = 0x10325476U;
    std::uint32_t h4 = 0xC3D2E1F0U;

    const std::size_t padded_size = ((input_size + 9 + 63) / 64) * 64;
    std::vector<std::uint8_t> padded(padded_size, 0);
    if (input_size != 0) {
        std::memcpy(padded.data(), input, input_size);
    }
    padded[input_size] = 0x80;
    write_be64(padded.data() + padded_size - 8,
               static_cast<std::uint64_t>(input_size) * 8U);

    for (std::size_t block = 0; block < padded_size; block += 64) {
        std::uint32_t w[80]{};
        for (std::size_t i = 0; i < 16; ++i) {
            w[i] = read_be32(padded.data() + block + i * 4);
        }
        for (std::size_t i = 16; i < 80; ++i) {
            w[i] = rotate_left(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }

        std::uint32_t a = h0;
        std::uint32_t b = h1;
        std::uint32_t c = h2;
        std::uint32_t d = h3;
        std::uint32_t e = h4;

        for (std::size_t i = 0; i < 80; ++i) {
            std::uint32_t f = 0;
            std::uint32_t k = 0;
            if (i < 20) {
                f = (b & c) | ((~b) & d);
                k = 0x5A827999U;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1U;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCU;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6U;
            }
            const std::uint32_t temp =
                rotate_left(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotate_left(b, 30);
            b = a;
            a = temp;
        }

        h0 += a;
        h1 += b;
        h2 += c;
        h3 += d;
        h4 += e;
    }

    std::array<std::uint8_t, 20> output{};
    write_be32(output.data(), h0);
    write_be32(output.data() + 4, h1);
    write_be32(output.data() + 8, h2);
    write_be32(output.data() + 12, h3);
    write_be32(output.data() + 16, h4);
    return output;
}

std::array<std::uint8_t, 8> des_encrypt(
    const std::array<std::uint8_t, 8>& key,
    const std::array<std::uint8_t, 8>& plaintext) {
    const std::uint64_t key_bits = read_be64(key.data());
    const std::uint64_t pc1 = permute(key_bits, kPc1, 56, 64);
    std::uint32_t c = static_cast<std::uint32_t>(pc1 >> 28U);
    std::uint32_t d = static_cast<std::uint32_t>(pc1 & 0x0FFFFFFFU);

    std::uint64_t subkeys[16]{};
    for (int round = 0; round < 16; ++round) {
        c = rotl28(c, kShifts[round]);
        d = rotl28(d, kShifts[round]);
        subkeys[round] =
            permute((static_cast<std::uint64_t>(c) << 28U) | d, kPc2, 48, 56);
    }

    const std::uint64_t input_bits = read_be64(plaintext.data());
    const std::uint64_t ip = permute(input_bits, kIp, 64, 64);
    std::uint32_t left = static_cast<std::uint32_t>(ip >> 32U);
    std::uint32_t right = static_cast<std::uint32_t>(ip & 0xFFFFFFFFU);

    for (int round = 0; round < 16; ++round) {
        const std::uint32_t next = left ^ des_f(right, subkeys[round]);
        left = right;
        right = next;
    }

    const std::uint64_t preoutput =
        (static_cast<std::uint64_t>(right) << 32U) | left;
    const std::uint64_t cipher = permute(preoutput, kFinalPermutation, 64, 64);

    std::array<std::uint8_t, 8> output{};
    write_be64(output.data(), cipher);
    return output;
}

namespace {

bool md4_callback(void*, const std::uint8_t* input, std::size_t input_size,
                  std::uint8_t* output) {
    const auto digest = md4(input, input_size);
    std::memcpy(output, digest.data(), digest.size());
    return true;
}

bool sha1_callback(void*, const std::uint8_t* input, std::size_t input_size,
                   std::uint8_t* output) {
    const auto digest = sha1(input, input_size);
    std::memcpy(output, digest.data(), digest.size());
    return true;
}

bool des_callback(void*, const std::uint8_t* key,
                  const std::uint8_t* plaintext, std::uint8_t* ciphertext) {
    std::array<std::uint8_t, 8> key_bytes{};
    std::array<std::uint8_t, 8> plaintext_bytes{};
    std::memcpy(key_bytes.data(), key, key_bytes.size());
    std::memcpy(plaintext_bytes.data(), plaintext, plaintext_bytes.size());
    const auto cipher = des_encrypt(key_bytes, plaintext_bytes);
    std::memcpy(ciphertext, cipher.data(), cipher.size());
    return true;
}

}  // namespace

mschapv2::CryptoBackend make_backend() {
    mschapv2::CryptoBackend backend;
    backend.md4 = {nullptr, md4_callback};
    backend.sha1 = {nullptr, sha1_callback};
    backend.des_encrypt = {nullptr, des_callback};
    return backend;
}

}  // namespace testcrypto
