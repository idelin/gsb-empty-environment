#include "rail50159/sha256.hpp"

#include <cstring>

namespace rail50159 {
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
    0x650A7354U, 0x766A0ABB, 0x81C2C92EU, 0x92722C85U,
    0xA2BFE8A1U, 0xA81A664BU, 0xC24B8B70U, 0xC76C51A3U,
    0xD192E819U, 0xD6990624U, 0xF40E3585U, 0x106AA070U,
    0x19A4C116U, 0x1E376C08U, 0x2748774CU, 0x34B0BCB5U,
    0x391C0CB3U, 0x4ED8AA4AU, 0x5B9CCA4FU, 0x682E6FF3U,
    0x748F82EEU, 0x78A5636FU, 0x84C87814U, 0x8CC70208U,
    0x90BEFFFAU, 0xA4506CEBU, 0xBEF9A3F7U, 0xC67178F2U,
};

constexpr std::uint32_t rotateRight(std::uint32_t value, unsigned int bits) {
    return (value >> bits) | (value << (32U - bits));
}

}  // namespace

Sha256::Sha256() {
    state_ = {0x6A09E667U, 0xBB67AE85U, 0x3C6EF372U, 0xA54FF53AU,
              0x510E527FU, 0x9B05688CU, 0x1F83D9ABU, 0x5BE0CD19U};
}

void Sha256::update(const std::uint8_t* data, std::size_t length) {
    bit_length_ += static_cast<std::uint64_t>(length) * 8U;

    if (buffer_length_ > 0) {
        const std::size_t needed = 64U - buffer_length_;
        const std::size_t copied = length < needed ? length : needed;
        std::memcpy(buffer_.data() + buffer_length_, data, copied);
        buffer_length_ += copied;
        data += copied;
        length -= copied;
        if (buffer_length_ == 64U) {
            compressBlock(buffer_.data());
            buffer_length_ = 0;
        }
    }

    while (length >= 64U) {
        compressBlock(data);
        data += 64U;
        length -= 64U;
    }

    if (length > 0) {
        std::memcpy(buffer_.data(), data, length);
        buffer_length_ = length;
    }
}

void Sha256::update(const Bytes& data) {
    update(data.data(), data.size());
}

std::array<std::uint8_t, 32> Sha256::finalize() {
    const std::uint64_t message_bits = bit_length_;

    buffer_[buffer_length_++] = 0x80U;
    if (buffer_length_ > 56U) {
        while (buffer_length_ < 64U) {
            buffer_[buffer_length_++] = 0U;
        }
        compressBlock(buffer_.data());
        buffer_length_ = 0;
    }

    while (buffer_length_ < 56U) {
        buffer_[buffer_length_++] = 0U;
    }

    for (int index = 7; index >= 0; --index) {
        buffer_[buffer_length_++] =
            static_cast<std::uint8_t>((message_bits >> (8U * index)) & 0xFFU);
    }
    compressBlock(buffer_.data());

    std::array<std::uint8_t, 32> digest{};
    for (std::size_t index = 0; index < 8U; ++index) {
        digest[index * 4U] = static_cast<std::uint8_t>((state_[index] >> 24) & 0xFFU);
        digest[index * 4U + 1U] =
            static_cast<std::uint8_t>((state_[index] >> 16) & 0xFFU);
        digest[index * 4U + 2U] =
            static_cast<std::uint8_t>((state_[index] >> 8) & 0xFFU);
        digest[index * 4U + 3U] = static_cast<std::uint8_t>(state_[index] & 0xFFU);
    }
    return digest;
}

std::array<std::uint8_t, 32> Sha256::hash(const std::uint8_t* data, std::size_t length) {
    Sha256 hasher;
    hasher.update(data, length);
    return hasher.finalize();
}

Bytes Sha256::hashBytes(const Bytes& data) {
    const auto digest = hash(data.data(), data.size());
    return Bytes(digest.begin(), digest.end());
}

void Sha256::compressBlock(const std::uint8_t block[64]) {
    std::array<std::uint32_t, 64> words{};
    for (std::size_t index = 0; index < 16U; ++index) {
        words[index] =
            (static_cast<std::uint32_t>(block[index * 4U]) << 24) |
            (static_cast<std::uint32_t>(block[index * 4U + 1U]) << 16) |
            (static_cast<std::uint32_t>(block[index * 4U + 2U]) << 8) |
            static_cast<std::uint32_t>(block[index * 4U + 3U]);
    }

    for (std::size_t index = 16U; index < 64U; ++index) {
        const std::uint32_t x = words[index - 15U];
        const std::uint32_t y = words[index - 2U];
        const std::uint32_t sigma0 = rotateRight(x, 7) ^ rotateRight(x, 18) ^ (x >> 3);
        const std::uint32_t sigma1 = rotateRight(y, 17) ^ rotateRight(y, 19) ^ (y >> 10);
        words[index] = words[index - 16U] + sigma0 + words[index - 7U] + sigma1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (std::size_t index = 0; index < 64U; ++index) {
        const std::uint32_t sigma1 = rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
        const std::uint32_t choose = (e & f) ^ (~e & g);
        const std::uint32_t temporary1 = h + sigma1 + choose + kRoundConstants[index] + words[index];
        const std::uint32_t sigma0 = rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
        const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temporary2 = sigma0 + majority;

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

}  // namespace rail50159
