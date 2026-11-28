#include "dcap/sha256.hpp"

#include <algorithm>

namespace dcap {
namespace {

constexpr std::array<std::uint32_t, 64> kRoundConstants = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

constexpr std::uint32_t rotate_right(std::uint32_t value, unsigned count) noexcept {
    return (value >> count) | (value << (32U - count));
}

constexpr std::uint32_t small_sigma0(std::uint32_t value) noexcept {
    return rotate_right(value, 7U) ^ rotate_right(value, 18U) ^ (value >> 3U);
}

constexpr std::uint32_t small_sigma1(std::uint32_t value) noexcept {
    return rotate_right(value, 17U) ^ rotate_right(value, 19U) ^ (value >> 10U);
}

constexpr std::uint32_t large_sigma0(std::uint32_t value) noexcept {
    return rotate_right(value, 2U) ^ rotate_right(value, 13U) ^ rotate_right(value, 22U);
}

constexpr std::uint32_t large_sigma1(std::uint32_t value) noexcept {
    return rotate_right(value, 6U) ^ rotate_right(value, 11U) ^ rotate_right(value, 25U);
}

constexpr std::uint32_t big_endian_word(const std::uint8_t* bytes) noexcept {
    return (static_cast<std::uint32_t>(bytes[0]) << 24U) |
           (static_cast<std::uint32_t>(bytes[1]) << 16U) |
           (static_cast<std::uint32_t>(bytes[2]) << 8U) |
           static_cast<std::uint32_t>(bytes[3]);
}

} // namespace

Sha256::Sha256() noexcept
    : state_{
          0x6a09e667U,
          0xbb67ae85U,
          0x3c6ef372U,
          0xa54ff53aU,
          0x510e527fU,
          0x9b05688cU,
          0x1f83d9abU,
          0x5be0cd19U,
      },
      buffer_{},
      buffer_size_(0),
      total_size_(0) {}

void Sha256::update_length(std::uint64_t byte_count) noexcept {
    total_size_ += byte_count;
}

void Sha256::transform(const std::uint8_t block[64]) noexcept {
    std::array<std::uint32_t, 64> schedule{};

    for (std::size_t index = 0; index < 16; ++index) {
        schedule[index] = big_endian_word(block + (index * 4U));
    }

    for (std::size_t index = 16; index < 64; ++index) {
        const std::uint32_t s0 = small_sigma0(schedule[index - 15U]);
        const std::uint32_t s1 = small_sigma1(schedule[index - 2U]);
        schedule[index] =
            schedule[index - 16U] + s0 + schedule[index - 7U] + s1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (std::size_t index = 0; index < 64; ++index) {
        const std::uint32_t sum1 = large_sigma1(e);
        const std::uint32_t choose = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 =
            h + sum1 + choose + kRoundConstants[index] + schedule[index];
        const std::uint32_t sum0 = large_sigma0(a);
        const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = sum0 + majority;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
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

void Sha256::update(const std::uint8_t* data, std::size_t size) noexcept {
    if (data == nullptr || size == 0U) {
        return;
    }

    update_length(static_cast<std::uint64_t>(size));

    std::size_t offset = 0;
    if (buffer_size_ != 0U) {
        const std::size_t available = buffer_.size() - buffer_size_;
        const std::size_t take = std::min(available, size);
        for (std::size_t index = 0; index < take; ++index) {
            buffer_[buffer_size_ + index] = data[index];
        }
        buffer_size_ += take;
        offset += take;
        if (buffer_size_ == buffer_.size()) {
            transform(buffer_.data());
            buffer_size_ = 0;
        }
    }

    while ((size - offset) >= buffer_.size()) {
        transform(data + offset);
        offset += buffer_.size();
    }

    if (offset < size) {
        const std::size_t remainder = size - offset;
        for (std::size_t index = 0; index < remainder; ++index) {
            buffer_[index] = data[offset + index];
        }
        buffer_size_ = remainder;
    }
}

Sha256Digest Sha256::finalize() noexcept {
    const std::uint64_t bit_length = total_size_ * 8U;

    buffer_[buffer_size_] = 0x80U;
    ++buffer_size_;

    if (buffer_size_ > 56U) {
        while (buffer_size_ < buffer_.size()) {
            buffer_[buffer_size_] = 0;
            ++buffer_size_;
        }
        transform(buffer_.data());
        buffer_size_ = 0;
    }

    while (buffer_size_ < 56U) {
        buffer_[buffer_size_] = 0;
        ++buffer_size_;
    }

    for (std::size_t index = 0; index < 8U; ++index) {
        const unsigned shift =
            56U - (static_cast<unsigned>(index) * 8U);
        buffer_[56U + index] =
            static_cast<std::uint8_t>(bit_length >> shift);
    }

    transform(buffer_.data());
    buffer_size_ = 0;

    Sha256Digest digest{};
    for (std::size_t index = 0; index < state_.size(); ++index) {
        const std::uint32_t word = state_[index];
        const std::size_t base = index * 4U;
        digest[base] = static_cast<std::uint8_t>(word >> 24U);
        digest[base + 1U] = static_cast<std::uint8_t>(word >> 16U);
        digest[base + 2U] = static_cast<std::uint8_t>(word >> 8U);
        digest[base + 3U] = static_cast<std::uint8_t>(word);
    }
    return digest;
}

Sha256Digest Sha256::hash(const std::uint8_t* data, std::size_t size) noexcept {
    Sha256 sha;
    sha.update(data, size);
    return sha.finalize();
}

} // namespace dcap
