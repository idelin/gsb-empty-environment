#include "ospfv3_security.hpp"

#include <algorithm>
#include <cstring>

namespace ospfv3 {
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

std::uint32_t rotate_right(std::uint32_t value, std::uint32_t amount) noexcept {
    return (value >> amount) | (value << (32U - amount));
}

void store_digest(
    const std::array<std::uint32_t, 8>& state,
    Digest256& digest) noexcept {
    for (std::size_t i = 0; i < state.size(); ++i) {
        const std::uint32_t word = state[i];
        digest[i * 4U] = static_cast<std::uint8_t>((word >> 24U) & 0xffU);
        digest[i * 4U + 1U] =
            static_cast<std::uint8_t>((word >> 16U) & 0xffU);
        digest[i * 4U + 2U] =
            static_cast<std::uint8_t>((word >> 8U) & 0xffU);
        digest[i * 4U + 3U] = static_cast<std::uint8_t>(word & 0xffU);
    }
}

}  // namespace

Sha256::Sha256()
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
      buffer_length_(0),
      total_bytes_(0),
      finalized_(false),
      final_digest_{} {}

void Sha256::transform(const std::uint8_t* block) {
    std::array<std::uint32_t, 64> schedule{};

    for (std::size_t i = 0; i < 16U; ++i) {
        const std::size_t offset = i * 4U;
        schedule[i] =
            (static_cast<std::uint32_t>(block[offset]) << 24U) |
            (static_cast<std::uint32_t>(block[offset + 1U]) << 16U) |
            (static_cast<std::uint32_t>(block[offset + 2U]) << 8U) |
            static_cast<std::uint32_t>(block[offset + 3U]);
    }

    for (std::size_t i = 16U; i < 64U; ++i) {
        const std::uint32_t sigma0 =
            rotate_right(schedule[i - 15U], 7U) ^
            rotate_right(schedule[i - 15U], 18U) ^
            (schedule[i - 15U] >> 3U);
        const std::uint32_t sigma1 =
            rotate_right(schedule[i - 2U], 17U) ^
            rotate_right(schedule[i - 2U], 19U) ^
            (schedule[i - 2U] >> 10U);
        schedule[i] =
            schedule[i - 16U] + sigma0 + schedule[i - 7U] + sigma1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (std::size_t i = 0; i < 64U; ++i) {
        const std::uint32_t choose = (e & f) ^ ((~e) & g);
        const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t sum1 =
            rotate_right(e, 6U) ^ rotate_right(e, 11U) ^
            rotate_right(e, 25U);
        const std::uint32_t sum0 =
            rotate_right(a, 2U) ^ rotate_right(a, 13U) ^
            rotate_right(a, 22U);
        const std::uint32_t temp1 =
            h + sum1 + choose + kRoundConstants[i] + schedule[i];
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

void Sha256::update(const std::uint8_t* data, std::size_t length) {
    if (finalized_ || length == 0U) {
        return;
    }

    total_bytes_ += static_cast<std::uint64_t>(length);
    std::size_t consumed = 0;

    if (buffer_length_ != 0U) {
        const std::size_t needed = 64U - buffer_length_;
        const std::size_t take = std::min(needed, length);
        std::memcpy(buffer_.data() + buffer_length_, data, take);
        buffer_length_ += take;
        consumed += take;

        if (buffer_length_ == 64U) {
            transform(buffer_.data());
            buffer_length_ = 0;
        }
    }

    while (length - consumed >= 64U) {
        transform(data + consumed);
        consumed += 64U;
    }

    if (consumed < length) {
        const std::size_t remaining = length - consumed;
        std::memcpy(buffer_.data(), data + consumed, remaining);
        buffer_length_ = remaining;
    }
}

Digest256 Sha256::finish() {
    if (finalized_) {
        return final_digest_;
    }

    const std::uint64_t bit_length = total_bytes_ * 8U;
    buffer_[buffer_length_] = 0x80U;
    ++buffer_length_;

    if (buffer_length_ > 56U) {
        std::fill(
            buffer_.begin() + static_cast<std::ptrdiff_t>(buffer_length_),
            buffer_.end(),
            0U);
        transform(buffer_.data());
        buffer_length_ = 0;
    }

    std::fill(
        buffer_.begin() + static_cast<std::ptrdiff_t>(buffer_length_),
        buffer_.begin() + 56,
        0U);

    for (std::size_t i = 0; i < 8U; ++i) {
        buffer_[56U + i] =
            static_cast<std::uint8_t>((bit_length >> (56U - i * 8U)) & 0xffU);
    }

    transform(buffer_.data());
    store_digest(state_, final_digest_);
    finalized_ = true;
    return final_digest_;
}

Digest256 Sha256::digest(const std::uint8_t* data, std::size_t length) {
    Sha256 sha;
    sha.update(data, length);
    return sha.finish();
}

HmacSha256::HmacSha256(const std::vector<std::uint8_t>& key)
    : HmacSha256(key.data(), key.size()) {}

HmacSha256::HmacSha256(const std::uint8_t* key, std::size_t key_length)
    : inner_(), opad_{} {
    std::array<std::uint8_t, 64> block{};

    if (key_length > 64U) {
        const Digest256 hashed_key = Sha256::digest(key, key_length);
        std::copy(hashed_key.begin(), hashed_key.end(), block.begin());
    } else if (key_length != 0U) {
        std::memcpy(block.data(), key, key_length);
    }

    std::array<std::uint8_t, 64> ipad{};
    for (std::size_t i = 0; i < 64U; ++i) {
        ipad[i] = static_cast<std::uint8_t>(block[i] ^ 0x36U);
        opad_[i] = static_cast<std::uint8_t>(block[i] ^ 0x5cU);
    }

    inner_.update(ipad.data(), ipad.size());
}

void HmacSha256::update(const std::uint8_t* data, std::size_t length) {
    inner_.update(data, length);
}

Digest256 HmacSha256::finish() {
    const Digest256 inner_digest = inner_.finish();
    Sha256 outer;
    outer.update(opad_.data(), opad_.size());
    outer.update(inner_digest.data(), inner_digest.size());
    return outer.finish();
}

Digest256 HmacSha256::compute(
    const std::uint8_t* key,
    std::size_t key_length,
    const std::uint8_t* data,
    std::size_t data_length) {
    HmacSha256 hmac(key, key_length);
    hmac.update(data, data_length);
    return hmac.finish();
}

}  // namespace ospfv3
