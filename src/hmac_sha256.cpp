#include "sctp_fw/hmac_sha256.h"

#include <array>
#include <cstring>
#include <vector>

namespace sctp_fw {
namespace {

constexpr std::array<std::uint32_t, 64> kRoundConstants = {
    0x428A2F98U, 0x71374491U, 0xB5C0FBCFU, 0xE9B5DBA5U,
    0x3956C25BU, 0x59F111F1U, 0x923F82A4U, 0xAB1C5ED5U,
    0xD807AA98U, 0x12835B01U, 0x243185BEU, 0x550C7DC3U,
    0x72BE5D74U, 0x80DEB1FEU, 0x9BDC06A7U, 0xC19BF174U,
    0xE49B69C1U, 0xEFBE4786U, 0x0FC19DC6U, 0x240CA1CCU,
    0x2DE92C6FU, 0x4A7484AAU, 0x5CB0A9DCU, 0x76F988DAU,
    0x983E5152U, 0xA831C66DU, 0xB00327C8U, 0xBF597FC7U,
    0xC6E00BF3U, 0xD5A79147U, 0x06CA6351U, 0x14292967U,
    0x27B70A85U, 0x2E1B2138U, 0x4D2C6DFCU, 0x53380D13U,
    0x650A7354U, 0x766A0ABBU, 0x81C2C92EU, 0x92722C85U,
    0xA2BFE8A1U, 0xA81A664BU, 0xC24B8B70U, 0xC76C51A3U,
    0xD192E819U, 0xD6990624U, 0xF40E3585U, 0x106AA070U,
    0x19A4C116U, 0x1E376C08U, 0x2748774CU, 0x34B0BCB5U,
    0x391C0CB3U, 0x4ED8AA4AU, 0x5B9CCA4FU, 0x682E6FF3U,
    0x748F82EEU, 0x78A5636FU, 0x84C87814U, 0x8CC70208U,
    0x90BEFFFAU, 0xA4506CEBU, 0xBEF9A3F7U, 0xC67178F2U,
};

constexpr std::array<std::uint32_t, 8> kInitialHash = {
    0x6A09E667U, 0xBB67AE85U, 0x3C6EF372U, 0xA54FF53AU,
    0x510E527FU, 0x9B05688CU, 0x1F83D9ABU, 0x5BE0CD19U,
};

constexpr std::uint32_t rotr(std::uint32_t value, std::uint32_t count) noexcept {
    return (value >> count) | (value << (32U - count));
}

void compress_block(std::array<std::uint32_t, 8>& hash,
                    const std::uint8_t* block) noexcept {
    std::array<std::uint32_t, 64> words{};
    for (std::size_t i = 0; i < 16; ++i) {
        const std::size_t base = i * 4U;
        words[i] = (static_cast<std::uint32_t>(block[base]) << 24U) |
                   (static_cast<std::uint32_t>(block[base + 1U]) << 16U) |
                   (static_cast<std::uint32_t>(block[base + 2U]) << 8U) |
                   static_cast<std::uint32_t>(block[base + 3U]);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t s0 = rotr(words[i - 15U], 7U) ^
                                 rotr(words[i - 15U], 18U) ^
                                 (words[i - 15U] >> 3U);
        const std::uint32_t s1 = rotr(words[i - 2U], 17U) ^
                                 rotr(words[i - 2U], 19U) ^
                                 (words[i - 2U] >> 10U);
        words[i] = words[i - 16U] + s0 + words[i - 7U] + s1;
    }

    std::uint32_t a = hash[0];
    std::uint32_t b = hash[1];
    std::uint32_t c = hash[2];
    std::uint32_t d = hash[3];
    std::uint32_t e = hash[4];
    std::uint32_t f = hash[5];
    std::uint32_t g = hash[6];
    std::uint32_t h = hash[7];

    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t s1 = rotr(e, 6U) ^ rotr(e, 11U) ^ rotr(e, 25U);
        const std::uint32_t ch = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 = h + s1 + ch + kRoundConstants[i] + words[i];
        const std::uint32_t s0 = rotr(a, 2U) ^ rotr(a, 13U) ^ rotr(a, 22U);
        const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = s0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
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

}  // namespace

Sha256Digest sha256(const std::uint8_t* data, std::size_t length) noexcept {
    std::array<std::uint32_t, 8> hash = kInitialHash;
    std::size_t offset = 0;
    if (data != nullptr) {
        while (length - offset >= 64U) {
            compress_block(hash, data + offset);
            offset += 64U;
        }
    }

    std::array<std::uint8_t, 128> tail{};
    const std::size_t remainder = length - offset;
    if (remainder > 0U) {
        if (data != nullptr) {
            std::memcpy(tail.data(), data + offset, remainder);
        }
    }
    tail[remainder] = 0x80U;

    const std::size_t padded_length = remainder < 56U ? 64U : 128U;
    const std::uint64_t bit_length = static_cast<std::uint64_t>(length) * 8U;
    const std::size_t length_offset = padded_length - 8U;
    for (std::size_t i = 0; i < 8; ++i) {
        const std::uint32_t shift = static_cast<std::uint32_t>(56U - i * 8U);
        tail[length_offset + i] =
            static_cast<std::uint8_t>((bit_length >> shift) & 0xFFU);
    }

    compress_block(hash, tail.data());
    if (padded_length == 128U) {
        compress_block(hash, tail.data() + 64U);
    }

    Sha256Digest digest{};
    for (std::size_t i = 0; i < 8; ++i) {
        digest[i * 4U] = static_cast<std::uint8_t>(hash[i] >> 24U);
        digest[i * 4U + 1U] = static_cast<std::uint8_t>(hash[i] >> 16U);
        digest[i * 4U + 2U] = static_cast<std::uint8_t>(hash[i] >> 8U);
        digest[i * 4U + 3U] = static_cast<std::uint8_t>(hash[i]);
    }
    return digest;
}

Sha256Digest hmac_sha256(const std::uint8_t* key, std::size_t key_length,
                         const std::uint8_t* data, std::size_t data_length) noexcept {
    std::array<std::uint8_t, 64> normalized_key{};
    if (key != nullptr) {
        if (key_length > 64U) {
            const Sha256Digest hashed = sha256(key, key_length);
            std::memcpy(normalized_key.data(), hashed.data(), hashed.size());
        } else if (key_length > 0U) {
            std::memcpy(normalized_key.data(), key, key_length);
        }
    }

    std::array<std::uint8_t, 64> inner_pad{};
    std::array<std::uint8_t, 64> outer_pad{};
    for (std::size_t i = 0; i < 64; ++i) {
        inner_pad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x36U);
        outer_pad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x5CU);
    }

    std::array<std::uint8_t, 64 + 4096> inner_buffer{};
    if (data_length > 4096U) {
        // The public fallback below handles arbitrarily large messages.
        std::vector<std::uint8_t> inner;
        inner.reserve(64U + data_length);
        inner.insert(inner.end(), inner_pad.begin(), inner_pad.end());
        if (data != nullptr && data_length > 0U) {
            inner.insert(inner.end(), data, data + data_length);
        }
        const Sha256Digest inner_hash = sha256(inner.data(), inner.size());

        std::vector<std::uint8_t> outer;
        outer.reserve(64U + inner_hash.size());
        outer.insert(outer.end(), outer_pad.begin(), outer_pad.end());
        outer.insert(outer.end(), inner_hash.begin(), inner_hash.end());
        return sha256(outer.data(), outer.size());
    }

    std::memcpy(inner_buffer.data(), inner_pad.data(), inner_pad.size());
    if (data != nullptr && data_length > 0U) {
        std::memcpy(inner_buffer.data() + 64U, data, data_length);
    }
    const Sha256Digest inner_hash = sha256(inner_buffer.data(), 64U + data_length);

    std::array<std::uint8_t, 64 + 32> outer_buffer{};
    std::memcpy(outer_buffer.data(), outer_pad.data(), outer_pad.size());
    std::memcpy(outer_buffer.data() + 64U, inner_hash.data(), inner_hash.size());
    return sha256(outer_buffer.data(), 64U + inner_hash.size());
}

bool constant_time_equal(const std::uint8_t* left, const std::uint8_t* right,
                         std::size_t length) noexcept {
    if (left == nullptr || right == nullptr) {
        return left == right && length == 0U;
    }
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference = static_cast<std::uint8_t>(difference | (left[i] ^ right[i]));
    }
    return difference == 0U;
}

}  // namespace sctp_fw
