#include "ripv2_auth/sha256.hpp"

#include "ripv2_auth/byte_order.hpp"

#include <cstring>

namespace ripauth {
namespace {

constexpr uint32_t kRoundConstants[64] = {
    0x428A2F98U, 0x71374491U, 0xB5C0FBCFU, 0xE9B5DBA5U,
    0x3956C25BU, 0x59F111F1U, 0x923F82A4U, 0xAB1C5ED5U,
    0xD807AA98U, 0x12835B01U, 0x243185BEU, 0x550C7DC3U,
    0x72BE5D74U, 0x80DEB1FEU, 0x9BDC06A7U, 0xC19BF174U,
    0xE49B69C1U, 0xEFBE4786U, 0x0FC19DC6U, 0x240CA1CCU,
    0x2DE92C6FU, 0x4A7484AAU, 0x5CB0A9DCU, 0x76F988DAU,
    0x983E5152U, 0xA831C66DU, 0xB00327C8U, 0xBF597FC7U,
    0xC6E00BF3U, 0xD5A79147U, 0x06CA6351U, 0x14292967U,
    0x27B70A85U, 0x2E1B2138U, 0x4D2C6DFCU, 0x53380D13U,
    0x650A7354U, 0x766A0ABB, 0x81C2C92EU, 0x92722C85U,
    0xA2BFE8A1U, 0xA81A664BU, 0xC24B8B70U, 0xC76C51A3U,
    0xD192E819U, 0xD6990624U, 0xF40E3585U, 0x106AA070U,
    0x19A4C116U, 0x1E376C08U, 0x2748774CU, 0x34B0BCB5U,
    0x391C0CB3U, 0x4ED8AA4AU, 0x5B9CCA4FU, 0x682E6FF3U,
    0x748F82EEU, 0x78A5636FU, 0x84C87814U, 0x8CC70208U,
    0x90BEFFFAU, 0xA4506CEBU, 0xBEF9A3F7U, 0xC67178F2U};

inline uint32_t rotate_right(uint32_t value, unsigned int shift) {
    return (value >> shift) | (value << (32U - shift));
}

}  // namespace

Sha256::Sha256() {
    state_ = {0x6A09E667U, 0xBB67AE85U, 0x3C6EF372U, 0xA54FF53AU,
              0x510E527FU, 0x9B05688CU, 0x1F83D9ABU, 0x5BE0CD19U};
}

void Sha256::update(const uint8_t* data, size_t length) {
    if (data == nullptr && length != 0) {
        return;
    }
    bit_length_ += static_cast<uint64_t>(length) * 8U;

    for (size_t index = 0; index < length; ++index) {
        buffer_[buffer_length_++] = data[index];
        if (buffer_length_ == kSha256BlockSize) {
            compress_block(buffer_.data());
            buffer_length_ = 0;
        }
    }
}

void Sha256::compress_block(const uint8_t* block) {
    std::array<uint32_t, 64> words{};
    for (size_t index = 0; index < 16; ++index) {
        words[index] = load_be32(block + index * 4);
    }
    for (size_t index = 16; index < 64; ++index) {
        const uint32_t x15 = words[index - 15];
        const uint32_t x2 = words[index - 2];
        const uint32_t s0 = rotate_right(x15, 7) ^ rotate_right(x15, 18) ^ (x15 >> 3);
        const uint32_t s1 = rotate_right(x2, 17) ^ rotate_right(x2, 19) ^ (x2 >> 10);
        words[index] = words[index - 16] + s0 + words[index - 7] + s1;
    }

    uint32_t a = state_[0];
    uint32_t b = state_[1];
    uint32_t c = state_[2];
    uint32_t d = state_[3];
    uint32_t e = state_[4];
    uint32_t f = state_[5];
    uint32_t g = state_[6];
    uint32_t h = state_[7];

    for (size_t round = 0; round < 64; ++round) {
        const uint32_t s1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
        const uint32_t choice = (e & f) ^ ((~e) & g);
        const uint32_t temporary1 = h + s1 + choice + kRoundConstants[round] + words[round];
        const uint32_t s0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
        const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temporary2 = s0 + majority;

        h = g;
        g = f;
        f = e;
        e = d + temporary1;
        d = c;
        c = b;
        b = a;
        a = temporary1 + temporary2;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

void Sha256::finish_padding() {
    if (finalized_) {
        return;
    }
    finalized_ = true;

    buffer_[buffer_length_++] = 0x80U;
    if (buffer_length_ > 56) {
        while (buffer_length_ < kSha256BlockSize) {
            buffer_[buffer_length_++] = 0x00U;
        }
        compress_block(buffer_.data());
        buffer_length_ = 0;
    }
    while (buffer_length_ < 56) {
        buffer_[buffer_length_++] = 0x00U;
    }

    uint8_t length_bytes[8];
    store_be32(length_bytes + 0, static_cast<uint32_t>(bit_length_ >> 32));
    store_be32(length_bytes + 4, static_cast<uint32_t>(bit_length_ & 0xFFFFFFFFU));
    std::memcpy(buffer_.data() + 56, length_bytes, sizeof(length_bytes));
    compress_block(buffer_.data());

    for (size_t index = 0; index < 8; ++index) {
        store_be32(digest_.data() + index * 4, state_[index]);
    }
}

Sha256Digest Sha256::finalize() {
    finish_padding();
    return digest_;
}

Sha256Digest Sha256::hash(const uint8_t* data, size_t length) {
    Sha256 hasher;
    hasher.update(data, length);
    return hasher.finalize();
}

std::string to_hex(const uint8_t* data, size_t length) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(length * 2);
    for (size_t index = 0; index < length; ++index) {
        result[index * 2] = digits[(data[index] >> 4) & 0x0FU];
        result[index * 2 + 1] = digits[data[index] & 0x0FU];
    }
    return result;
}

std::string to_hex(const Sha256Digest& digest) {
    return to_hex(digest.data(), digest.size());
}

bool constant_time_equal(const uint8_t* left, const uint8_t* right, size_t length) {
    uint8_t difference = 0;
    for (size_t index = 0; index < length; ++index) {
        difference = static_cast<uint8_t>(difference ^ left[index] ^ right[index]);
    }
    return difference == 0;
}

bool constant_time_equal(const Sha256Digest& left, const Sha256Digest& right) {
    return constant_time_equal(left.data(), right.data(), left.size());
}

}  // namespace ripauth
