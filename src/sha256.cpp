#include "sha256.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace sgxverify {
namespace detail {
namespace {

constexpr std::array<std::uint32_t, 64U> kRoundConstants = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU,
    0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U, 0xd807aa98U, 0x12835b01U,
    0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U,
    0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U,
    0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U,
    0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
    0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U,
    0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U, 0x1e376c08U,
    0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU,
    0x682e6ff3U, 0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

constexpr std::uint32_t rotate_right(std::uint32_t value,
                                     std::uint32_t count) noexcept {
    return static_cast<std::uint32_t>((value >> count) |
                                      (value << (32U - count)));
}

std::uint32_t read_be32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0U]) << 24U) |
           (static_cast<std::uint32_t>(data[1U]) << 16U) |
           (static_cast<std::uint32_t>(data[2U]) << 8U) |
           static_cast<std::uint32_t>(data[3U]);
}

}  // namespace

Sha256::Sha256() noexcept
    : state_{0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
             0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U} {}

void Sha256::update(const std::uint8_t* data, std::size_t size) noexcept {
    if (data == nullptr || size == 0U) {
        return;
    }

    for (std::size_t index = 0U; index < size; ++index) {
        block_[block_len_] = data[index];
        ++block_len_;
        if (block_len_ == block_.size()) {
            process_block(block_.data());
            block_len_ = 0U;
        }
    }
    total_len_ += static_cast<std::uint64_t>(size);
}

void Sha256::process_block(const std::uint8_t* block) noexcept {
    std::array<std::uint32_t, 64U> schedule{};

    for (std::size_t index = 0U; index < 16U; ++index) {
        schedule[index] = read_be32(block + (index * 4U));
    }

    for (std::size_t index = 16U; index < 64U; ++index) {
        const std::uint32_t s0 =
            rotate_right(schedule[index - 15U], 7U) ^
            rotate_right(schedule[index - 15U], 18U) ^
            (schedule[index - 15U] >> 3U);
        const std::uint32_t s1 =
            rotate_right(schedule[index - 2U], 17U) ^
            rotate_right(schedule[index - 2U], 19U) ^
            (schedule[index - 2U] >> 10U);
        schedule[index] =
            schedule[index - 16U] + s0 + schedule[index - 7U] + s1;
    }

    std::uint32_t a = state_[0U];
    std::uint32_t b = state_[1U];
    std::uint32_t c = state_[2U];
    std::uint32_t d = state_[3U];
    std::uint32_t e = state_[4U];
    std::uint32_t f = state_[5U];
    std::uint32_t g = state_[6U];
    std::uint32_t h = state_[7U];

    for (std::size_t index = 0U; index < 64U; ++index) {
        const std::uint32_t sigma1 =
            rotate_right(e, 6U) ^ rotate_right(e, 11U) ^ rotate_right(e, 25U);
        const std::uint32_t choose = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 =
            h + sigma1 + choose + kRoundConstants[index] + schedule[index];
        const std::uint32_t sigma0 =
            rotate_right(a, 2U) ^ rotate_right(a, 13U) ^ rotate_right(a, 22U);
        const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = sigma0 + majority;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state_[0U] += a;
    state_[1U] += b;
    state_[2U] += c;
    state_[3U] += d;
    state_[4U] += e;
    state_[5U] += f;
    state_[6U] += g;
    state_[7U] += h;
}

Digest256 Sha256::finish() noexcept {
    const std::uint64_t bit_len = total_len_ * 8U;

    block_[block_len_] = 0x80U;
    ++block_len_;

    if (block_len_ > 56U) {
        while (block_len_ < block_.size()) {
            block_[block_len_] = 0U;
            ++block_len_;
        }
        process_block(block_.data());
        block_len_ = 0U;
    }

    while (block_len_ < 56U) {
        block_[block_len_] = 0U;
        ++block_len_;
    }

    for (std::size_t index = 0U; index < 8U; ++index) {
        const std::uint32_t shift =
            static_cast<std::uint32_t>(56U - (index * 8U));
        block_[56U + index] = static_cast<std::uint8_t>(
            (bit_len >> shift) & 0xffU);
    }
    process_block(block_.data());

    Digest256 digest{};
    for (std::size_t index = 0U; index < state_.size(); ++index) {
        digest.bytes[index * 4U] =
            static_cast<std::uint8_t>((state_[index] >> 24U) & 0xffU);
        digest.bytes[(index * 4U) + 1U] =
            static_cast<std::uint8_t>((state_[index] >> 16U) & 0xffU);
        digest.bytes[(index * 4U) + 2U] =
            static_cast<std::uint8_t>((state_[index] >> 8U) & 0xffU);
        digest.bytes[(index * 4U) + 3U] =
            static_cast<std::uint8_t>(state_[index] & 0xffU);
    }
    return digest;
}

}  // namespace detail

namespace crypto {

Digest256 sha256(const std::uint8_t* data, std::size_t size) noexcept {
    detail::Sha256 hasher;
    hasher.update(data, size);
    return hasher.finish();
}

}  // namespace crypto
}  // namespace sgxverify
