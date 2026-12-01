#include "checksums.hpp"

#include "byte_codec.hpp"

#include <array>
#include <cstring>
#include <vector>

namespace btrfs_guard::checksum {

namespace {

constexpr std::uint32_t kCrc32cReflectedPoly = UINT32_C(0x82F63B78);

constexpr std::uint32_t crc32cRow(std::uint32_t index) {
    std::uint32_t crc = index;
    for (int bit = 0; bit < 8; ++bit) {
        if ((crc & 1U) != 0) {
            crc = (crc >> 1) ^ kCrc32cReflectedPoly;
        } else {
            crc >>= 1;
        }
    }
    return crc;
}

constexpr std::array<std::uint32_t, 256> kCrc32cTable = []() constexpr {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256U; ++i) {
        table[static_cast<std::size_t>(i)] = crc32cRow(i);
    }
    return table;
}();

constexpr std::array<std::uint32_t, 64> kSha256K = {{
    UINT32_C(0x428a2f98), UINT32_C(0x71374491), UINT32_C(0xb5c0fbcf),
    UINT32_C(0xe9b5dba5), UINT32_C(0x3956c25b), UINT32_C(0x59f111f1),
    UINT32_C(0x923f82a4), UINT32_C(0xab1c5ed5), UINT32_C(0xd807aa98),
    UINT32_C(0x12835b01), UINT32_C(0x243185be), UINT32_C(0x550c7dc3),
    UINT32_C(0x72be5d74), UINT32_C(0x80deb1fe), UINT32_C(0x9bdc06a7),
    UINT32_C(0xc19bf174), UINT32_C(0xe49b69c1), UINT32_C(0xefbe4786),
    UINT32_C(0x0fc19dc6), UINT32_C(0x240ca1cc), UINT32_C(0x2de92c6f),
    UINT32_C(0x4a7484aa), UINT32_C(0x5cb0a9dc), UINT32_C(0x76f988da),
    UINT32_C(0x983e5152), UINT32_C(0xa831c66d), UINT32_C(0xb00327c8),
    UINT32_C(0xbf597fc7), UINT32_C(0xc6e00bf3), UINT32_C(0xd5a79147),
    UINT32_C(0x06ca6351), UINT32_C(0x14292967), UINT32_C(0x27b70a85),
    UINT32_C(0x2e1b2138), UINT32_C(0x4d2c6dfc), UINT32_C(0x53380d13),
    UINT32_C(0x650a7354), UINT32_C(0x766a0abb), UINT32_C(0x81c2c92e),
    UINT32_C(0x92722c85), UINT32_C(0xa2bfe8a1), UINT32_C(0xa81a664b),
    UINT32_C(0xc24b8b70), UINT32_C(0xc76c51a3), UINT32_C(0xd192e819),
    UINT32_C(0xd6990624), UINT32_C(0xf40e3585), UINT32_C(0x106aa070),
    UINT32_C(0x19a4c116), UINT32_C(0x1e376c08), UINT32_C(0x2748774c),
    UINT32_C(0x34b0bcb5), UINT32_C(0x391c0cb3), UINT32_C(0x4ed8aa4a),
    UINT32_C(0x5b9cca4f), UINT32_C(0x682e6ff3), UINT32_C(0x748f82ee),
    UINT32_C(0x78a5636f), UINT32_C(0x84c87814), UINT32_C(0x8cc70208),
    UINT32_C(0x90befffa), UINT32_C(0xa4506ceb), UINT32_C(0xbef9a3f7),
    UINT32_C(0xc67178f2)}};

inline std::uint32_t rotr32(std::uint32_t value, unsigned int bits) {
    return (value >> bits) | (value << (32U - bits));
}

} // namespace

std::uint32_t crc32c(const std::uint8_t* data, std::size_t length) {
    std::uint32_t crc = UINT32_C(0xFFFFFFFF);
    for (std::size_t i = 0; i < length; ++i) {
        const std::uint32_t index =
            (crc ^ static_cast<std::uint32_t>(data[i])) & 0xFFU;
        crc = kCrc32cTable[static_cast<std::size_t>(index)] ^ (crc >> 8);
    }
    return crc ^ UINT32_C(0xFFFFFFFF);
}

void sha256(const std::uint8_t* data, std::size_t length,
            std::uint8_t digest[32]) {
    std::uint32_t state[8] = {
        UINT32_C(0x6a09e667), UINT32_C(0xbb67ae85),
        UINT32_C(0x3c6ef372), UINT32_C(0xa54ff53a),
        UINT32_C(0x510e527f), UINT32_C(0x9b05688c),
        UINT32_C(0x1f83d9ab), UINT32_C(0x5be0cd19)};

    // Total padded length = message + 0x80 + length field; round up to 64.
    const std::uint64_t bit_length =
        static_cast<std::uint64_t>(length) * 8ULL;
    const std::size_t padding =
        (length % 64U < 56U) ? (56U - length % 64U)
                             : (120U - length % 64U);
    const std::size_t total = length + padding + 8U;

    std::vector<std::uint8_t> buffer;
    buffer.reserve(total);
    if (length != 0) {
        buffer.insert(buffer.end(), data, data + length);
    }
    buffer.push_back(0x80U);
    buffer.insert(buffer.end(), padding - 1U, 0x00U);
    for (int i = 7; i >= 0; --i) {
        buffer.push_back(static_cast<std::uint8_t>(
            (bit_length >> (8 * i)) & 0xFFU));
    }

    for (std::size_t offset = 0; offset < total; offset += 64U) {
        std::uint32_t words[64];
        for (unsigned int i = 0; i < 16U; ++i) {
            const std::size_t base = offset + static_cast<std::size_t>(i) * 4U;
            words[i] =
                (static_cast<std::uint32_t>(buffer[base]) << 24) |
                (static_cast<std::uint32_t>(buffer[base + 1U]) << 16) |
                (static_cast<std::uint32_t>(buffer[base + 2U]) << 8) |
                static_cast<std::uint32_t>(buffer[base + 3U]);
        }
        for (unsigned int i = 16U; i < 64U; ++i) {
            const std::uint32_t w15 = words[i - 15U];
            const std::uint32_t w2 = words[i - 2U];
            const std::uint32_t s0 =
                rotr32(w15, 7U) ^ rotr32(w15, 18U) ^ (w15 >> 3);
            const std::uint32_t s1 =
                rotr32(w2, 17U) ^ rotr32(w2, 19U) ^ (w2 >> 10);
            words[i] = words[i - 16U] + s0 + words[i - 7U] + s1;
        }

        std::uint32_t a = state[0];
        std::uint32_t b = state[1];
        std::uint32_t c = state[2];
        std::uint32_t d = state[3];
        std::uint32_t e = state[4];
        std::uint32_t f = state[5];
        std::uint32_t g = state[6];
        std::uint32_t h = state[7];

        for (unsigned int i = 0; i < 64U; ++i) {
            const std::uint32_t s1 =
                rotr32(e, 6U) ^ rotr32(e, 11U) ^ rotr32(e, 25U);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 =
                h + s1 + ch + kSha256K[i] + words[i];
            const std::uint32_t s0 =
                rotr32(a, 2U) ^ rotr32(a, 13U) ^ rotr32(a, 22U);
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

        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    }

    for (unsigned int i = 0; i < 8U; ++i) {
        digest[static_cast<std::size_t>(i) * 4U] =
            static_cast<std::uint8_t>((state[i] >> 24) & 0xFFU);
        digest[static_cast<std::size_t>(i) * 4U + 1U] =
            static_cast<std::uint8_t>((state[i] >> 16) & 0xFFU);
        digest[static_cast<std::size_t>(i) * 4U + 2U] =
            static_cast<std::uint8_t>((state[i] >> 8) & 0xFFU);
        digest[static_cast<std::size_t>(i) * 4U + 3U] =
            static_cast<std::uint8_t>(state[i] & 0xFFU);
    }
}

void computeDigest(std::uint16_t csum_type, const std::uint8_t* data,
                   std::size_t length, std::uint8_t digest[32]) {
    std::memset(digest, 0, 32);
    if (csum_type == 0U) {
        codec::storeLe32(digest, crc32c(data, length));
    } else if (csum_type == 2U) {
        sha256(data, length, digest);
    }
}

bool constantTimeEqual(const std::uint8_t* a, const std::uint8_t* b,
                       std::size_t length) {
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < length; ++i) {
        diff = static_cast<std::uint8_t>(
            diff ^ static_cast<std::uint8_t>(a[i] ^ b[i]));
    }
    return diff == 0;
}

} // namespace btrfs_guard::checksum
