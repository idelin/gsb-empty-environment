#include "u2f/sha256.hpp"

#include <cstring>

namespace u2f {

namespace {

constexpr std::array<uint32_t, 64> kRoundConstants = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

constexpr uint32_t rotr32(uint32_t value, unsigned int shift) noexcept {
    return (value >> shift) | (value << (32u - shift));
}

constexpr uint32_t choose(uint32_t x, uint32_t y, uint32_t z) noexcept {
    return (x & y) ^ (~x & z);
}

constexpr uint32_t majority(uint32_t x, uint32_t y, uint32_t z) noexcept {
    return (x & y) ^ (x & z) ^ (y & z);
}

constexpr uint32_t sigma0(uint32_t x) noexcept {
    return rotr32(x, 2) ^ rotr32(x, 13) ^ rotr32(x, 22);
}

constexpr uint32_t sigma1(uint32_t x) noexcept {
    return rotr32(x, 6) ^ rotr32(x, 11) ^ rotr32(x, 25);
}

constexpr uint32_t lower_sigma0(uint32_t x) noexcept {
    return rotr32(x, 7) ^ rotr32(x, 18) ^ (x >> 3);
}

constexpr uint32_t lower_sigma1(uint32_t x) noexcept {
    return rotr32(x, 17) ^ rotr32(x, 19) ^ (x >> 10);
}

constexpr uint8_t hex_nibble(uint8_t value) noexcept {
    return static_cast<uint8_t>(value < 10 ? ('0' + value) : ('a' + value - 10));
}

} // namespace

Sha256::Sha256() noexcept {
    reset();
}

void Sha256::reset() noexcept {
    state_ = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
              0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    buffer_.fill(0);
    bit_length_ = 0;
    buffer_length_ = 0;
}

void Sha256::transform(const uint8_t block[64]) noexcept {
    std::array<uint32_t, 64> schedule{};
    for (std::size_t i = 0; i < 16; ++i) {
        const std::size_t offset = i * 4;
        schedule[i] = (static_cast<uint32_t>(block[offset]) << 24) |
                      (static_cast<uint32_t>(block[offset + 1]) << 16) |
                      (static_cast<uint32_t>(block[offset + 2]) << 8) |
                      static_cast<uint32_t>(block[offset + 3]);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        schedule[i] = lower_sigma1(schedule[i - 2]) + schedule[i - 7] +
                      lower_sigma0(schedule[i - 15]) + schedule[i - 16];
    }

    uint32_t a = state_[0];
    uint32_t b = state_[1];
    uint32_t c = state_[2];
    uint32_t d = state_[3];
    uint32_t e = state_[4];
    uint32_t f = state_[5];
    uint32_t g = state_[6];
    uint32_t h = state_[7];

    for (std::size_t i = 0; i < 64; ++i) {
        const uint32_t temp1 = h + sigma1(e) + choose(e, f, g) +
                               kRoundConstants[i] + schedule[i];
        const uint32_t temp2 = sigma0(a) + majority(a, b, c);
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

void Sha256::update(const uint8_t* data, std::size_t size) noexcept {
    if (data == nullptr || size == 0) {
        return;
    }
    bit_length_ += static_cast<uint64_t>(size) * 8ULL;

    while (size > 0) {
        const std::size_t available = 64u - buffer_length_;
        const std::size_t take = size < available ? size : available;
        std::memcpy(buffer_.data() + buffer_length_, data, take);
        buffer_length_ += take;
        data += take;
        size -= take;

        if (buffer_length_ == 64) {
            transform(buffer_.data());
            buffer_length_ = 0;
        }
    }
}

Sha256Digest Sha256::finalize() noexcept {
    const uint64_t bit_length = bit_length_;

    buffer_[buffer_length_] = 0x80u;
    ++buffer_length_;

    if (buffer_length_ > 56) {
        while (buffer_length_ < 64) {
            buffer_[buffer_length_] = 0x00u;
            ++buffer_length_;
        }
        transform(buffer_.data());
        buffer_length_ = 0;
    }

    while (buffer_length_ < 56) {
        buffer_[buffer_length_] = 0x00u;
        ++buffer_length_;
    }

    for (int shift = 56; shift >= 0; shift -= 8) {
        buffer_[buffer_length_] =
            static_cast<uint8_t>((bit_length >> static_cast<unsigned>(shift)) & 0xFFULL);
        ++buffer_length_;
    }
    transform(buffer_.data());

    Sha256Digest digest{};
    for (std::size_t i = 0; i < 8; ++i) {
        digest[i * 4] = static_cast<uint8_t>((state_[i] >> 24) & 0xFFu);
        digest[i * 4 + 1] = static_cast<uint8_t>((state_[i] >> 16) & 0xFFu);
        digest[i * 4 + 2] = static_cast<uint8_t>((state_[i] >> 8) & 0xFFu);
        digest[i * 4 + 3] = static_cast<uint8_t>(state_[i] & 0xFFu);
    }

    reset();
    return digest;
}

Sha256Digest sha256(const uint8_t* data, std::size_t size) noexcept {
    Sha256 hasher;
    hasher.update(data, size);
    return hasher.finalize();
}

Sha256Digest sha256(Bytes data) noexcept {
    return sha256(data.data(), data.size());
}

Sha256Digest sha256(std::string_view data) noexcept {
    return sha256(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

std::string to_hex(const uint8_t* data, std::size_t size) {
    std::string result;
    result.resize(size * 2u);
    for (std::size_t i = 0; i < size; ++i) {
        result[i * 2] = static_cast<char>(hex_nibble(static_cast<uint8_t>(data[i] >> 4)));
        result[i * 2 + 1] = static_cast<char>(hex_nibble(static_cast<uint8_t>(data[i] & 0x0Fu)));
    }
    return result;
}

std::string to_hex(const Sha256Digest& digest) {
    return to_hex(digest.data(), digest.size());
}

} // namespace u2f
