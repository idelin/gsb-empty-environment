#include "dnssec/sha1.hpp"

#include <cstring>

namespace dnssec {
namespace {

constexpr std::uint32_t rotl(std::uint32_t value, std::uint32_t shift) noexcept {
    return static_cast<std::uint32_t>((value << shift) | (value >> (32U - shift)));
}

}  // namespace

Sha1::Sha1() noexcept {
    reset();
}

void Sha1::reset() noexcept {
    state_ = {0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U, 0xC3D2E1F0U};
    buffer_.fill(0);
    bit_length_ = 0;
    buffer_used_ = 0;
}

void Sha1::update(const std::vector<std::uint8_t>& data) noexcept {
    update(data.data(), data.size());
}

void Sha1::update(const std::uint8_t* data, std::size_t length) noexcept {
    bit_length_ += static_cast<std::uint64_t>(length) * 8U;

    std::size_t index = 0;
    if (buffer_used_ > 0) {
        while (index < length && buffer_used_ < buffer_.size()) {
            buffer_[buffer_used_++] = data[index++];
        }
        if (buffer_used_ == buffer_.size()) {
            compress(buffer_.data());
            buffer_used_ = 0;
        }
    }

    while (index + 64 <= length) {
        compress(data + index);
        index += 64;
    }

    while (index < length) {
        buffer_[buffer_used_++] = data[index++];
    }
}

void Sha1::compress(const std::uint8_t block[64]) noexcept {
    std::array<std::uint32_t, 80> w{};
    for (std::size_t i = 0; i < 16; ++i) {
        const std::size_t base = i * 4;
        w[i] = static_cast<std::uint32_t>(
            (static_cast<std::uint32_t>(block[base]) << 24U) |
            (static_cast<std::uint32_t>(block[base + 1]) << 16U) |
            (static_cast<std::uint32_t>(block[base + 2]) << 8U) |
            static_cast<std::uint32_t>(block[base + 3]));
    }
    for (std::size_t i = 16; i < 80; ++i) {
        w[i] = rotl(static_cast<std::uint32_t>(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]), 1U);
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];

    for (std::uint32_t i = 0; i < 80U; ++i) {
        std::uint32_t f;
        std::uint32_t k;
        if (i < 20U) {
            f = static_cast<std::uint32_t>((b & c) | (~b & d));
            k = 0x5A827999U;
        } else if (i < 40U) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1U;
        } else if (i < 60U) {
            f = static_cast<std::uint32_t>((b & c) | (b & d) | (c & d));
            k = 0x8F1BBCDCU;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6U;
        }

        const std::uint32_t temp = static_cast<std::uint32_t>(
            rotl(a, 5U) + f + e + k + w[i]);
        e = d;
        d = c;
        c = rotl(b, 30U);
        b = a;
        a = temp;
    }

    state_[0] = static_cast<std::uint32_t>(state_[0] + a);
    state_[1] = static_cast<std::uint32_t>(state_[1] + b);
    state_[2] = static_cast<std::uint32_t>(state_[2] + c);
    state_[3] = static_cast<std::uint32_t>(state_[3] + d);
    state_[4] = static_cast<std::uint32_t>(state_[4] + e);
}

Sha1Digest Sha1::finish() noexcept {
    const std::uint64_t total_bits = bit_length_;

    buffer_[buffer_used_++] = 0x80U;

    if (buffer_used_ > 56U) {
        while (buffer_used_ < buffer_.size()) {
            buffer_[buffer_used_++] = 0U;
        }
        compress(buffer_.data());
        buffer_used_ = 0;
    }

    while (buffer_used_ < 56U) {
        buffer_[buffer_used_++] = 0U;
    }

    for (std::size_t i = 0; i < 8; ++i) {
        const unsigned shift = static_cast<unsigned>(56U - i * 8U);
        buffer_[56U + i] = static_cast<std::uint8_t>((total_bits >> shift) & 0xFFU);
    }
    compress(buffer_.data());

    Sha1Digest digest{};
    for (std::size_t i = 0; i < state_.size(); ++i) {
        digest[i * 4] = static_cast<std::uint8_t>((state_[i] >> 24U) & 0xFFU);
        digest[i * 4 + 1] = static_cast<std::uint8_t>((state_[i] >> 16U) & 0xFFU);
        digest[i * 4 + 2] = static_cast<std::uint8_t>((state_[i] >> 8U) & 0xFFU);
        digest[i * 4 + 3] = static_cast<std::uint8_t>(state_[i] & 0xFFU);
    }

    reset();
    return digest;
}

Sha1Digest Sha1::hash(const std::uint8_t* data, std::size_t length) noexcept {
    Sha1 hasher;
    hasher.update(data, length);
    return hasher.finish();
}

Sha1Digest Sha1::hash(const std::vector<std::uint8_t>& data) noexcept {
    return hash(data.data(), data.size());
}

}  // namespace dnssec
