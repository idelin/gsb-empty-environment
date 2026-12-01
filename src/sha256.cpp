#include "gsb/sha256.hpp"

#include <algorithm>
#include <cstring>

namespace gsb {
namespace {

constexpr std::uint32_t kRoundConstants[64] = {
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

std::uint32_t rotate_right(std::uint32_t value, unsigned int bits) noexcept {
    return (value >> bits) | (value << (32U - bits));
}

std::uint32_t load_big_endian32(const std::uint8_t* pointer) noexcept {
    return (static_cast<std::uint32_t>(pointer[0]) << 24) |
           (static_cast<std::uint32_t>(pointer[1]) << 16) |
           (static_cast<std::uint32_t>(pointer[2]) << 8) |
           static_cast<std::uint32_t>(pointer[3]);
}

void store_big_endian32(std::uint8_t* pointer, std::uint32_t value) noexcept {
    pointer[0] = static_cast<std::uint8_t>((value >> 24) & 0xffU);
    pointer[1] = static_cast<std::uint8_t>((value >> 16) & 0xffU);
    pointer[2] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
    pointer[3] = static_cast<std::uint8_t>(value & 0xffU);
}

}  // namespace

Sha256::Sha256() noexcept
    : state_{0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
            0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U},
      buffer_length_(0),
      total_bytes_(0),
      finalized_(false) {
    std::memset(buffer_, 0, sizeof(buffer_));
}

void Sha256::compress(const std::uint8_t block[64]) noexcept {
    std::uint32_t words[64];

    for (std::size_t index = 0; index < 16; ++index) {
        words[index] = load_big_endian32(block + index * 4U);
    }

    for (std::size_t index = 16; index < 64; ++index) {
        const std::uint32_t previous_15 = words[index - 15];
        const std::uint32_t previous_2 = words[index - 2];
        const std::uint32_t sigma_0 =
            rotate_right(previous_15, 7) ^ rotate_right(previous_15, 18) ^
            (previous_15 >> 3);
        const std::uint32_t sigma_1 =
            rotate_right(previous_2, 17) ^ rotate_right(previous_2, 19) ^
            (previous_2 >> 10);
        words[index] = words[index - 16] + sigma_0 + words[index - 7] + sigma_1;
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
        const std::uint32_t sigma_e =
            rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
        const std::uint32_t choose = (e & f) ^ ((~e) & g);
        const std::uint32_t temp_1 =
            h + sigma_e + choose + kRoundConstants[index] + words[index];
        const std::uint32_t sigma_a =
            rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
        const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp_2 = sigma_a + majority;

        h = g;
        g = f;
        f = e;
        e = d + temp_1;
        d = c;
        c = b;
        b = a;
        a = temp_1 + temp_2;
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
    if (size == 0) {
        return;
    }

    const std::uint8_t* cursor = data;
    std::size_t remaining = size;

    if (buffer_length_ != 0) {
        const std::size_t take = std::min(sizeof(buffer_) - buffer_length_, remaining);
        std::copy(cursor, cursor + take, buffer_ + buffer_length_);
        buffer_length_ += take;
        cursor += take;
        remaining -= take;

        if (buffer_length_ == sizeof(buffer_)) {
            compress(buffer_);
            buffer_length_ = 0;
        }
    }

    while (remaining >= sizeof(buffer_)) {
        compress(cursor);
        cursor += sizeof(buffer_);
        remaining -= sizeof(buffer_);
    }

    if (remaining != 0) {
        std::copy(cursor, cursor + remaining, buffer_);
        buffer_length_ = remaining;
    }

    total_bytes_ += static_cast<std::uint64_t>(size);
}

Sha256Digest Sha256::final_digest() noexcept {
    if (finalized_) {
        Sha256Digest result{};
        for (std::size_t index = 0; index < 8; ++index) {
            store_big_endian32(result.data() + index * 4U, state_[index]);
        }
        return result;
    }

    const std::uint64_t bit_length = total_bytes_ << 3;
    buffer_[buffer_length_] = 0x80U;
    ++buffer_length_;

    if (buffer_length_ > 56U) {
        while (buffer_length_ < sizeof(buffer_)) {
            buffer_[buffer_length_] = 0U;
            ++buffer_length_;
        }
        compress(buffer_);
        buffer_length_ = 0;
    }

    while (buffer_length_ < 56U) {
        buffer_[buffer_length_] = 0U;
        ++buffer_length_;
    }

    for (std::size_t index = 0; index < 8; ++index) {
        const unsigned int shift = static_cast<unsigned int>(56 - index * 8U);
        buffer_[56U + index] =
            static_cast<std::uint8_t>((bit_length >> shift) & 0xffU);
    }

    compress(buffer_);
    finalized_ = true;

    Sha256Digest result{};
    for (std::size_t index = 0; index < 8; ++index) {
        store_big_endian32(result.data() + index * 4U, state_[index]);
    }
    return result;
}

Sha256Digest Sha256::hash(const std::uint8_t* data, std::size_t size) noexcept {
    Sha256 hasher;
    hasher.update(data, size);
    return hasher.final_digest();
}

Sha256Digest Sha256::hash(const std::vector<std::uint8_t>& data) noexcept {
    return hash(data.data(), data.size());
}

bool constant_time_equal(const Sha256Digest& expected, const Sha256Digest& actual) noexcept {
    std::uint8_t difference = 0;
    for (std::size_t index = 0; index < expected.size(); ++index) {
        difference = static_cast<std::uint8_t>(difference ^ expected[index] ^ actual[index]);
    }
    return difference == 0;
}

}  // namespace gsb
