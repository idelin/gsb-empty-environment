#include "teap/sha256.hpp"

#include <cstring>

namespace teap {

namespace {

constexpr std::array<std::uint32_t, 64> kRoundConstants = {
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
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

std::uint32_t rotr(std::uint32_t value, unsigned int bits) noexcept {
    return (value >> bits) | (value << (32 - bits));
}

} // namespace

Sha256::Sha256() noexcept {
    reset();
}

void Sha256::reset() noexcept {
    state_ = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
              0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    buffer_.fill(0);
    buffer_length_ = 0;
    bit_length_ = 0;
    finalized_ = false;
}

void Sha256::update(ByteView data) noexcept {
    update(data.data(), data.size());
}

void Sha256::update(const Byte* data, std::size_t size) noexcept {
    if (finalized_ || data == nullptr) {
        return;
    }
    bit_length_ += static_cast<std::uint64_t>(size) * 8U;

    if (buffer_length_ != 0) {
        const std::size_t needed = 64 - buffer_length_;
        const std::size_t copied = std::min(size, needed);
        std::memcpy(buffer_.data() + buffer_length_, data, copied);
        buffer_length_ += copied;
        data += copied;
        size -= copied;
        if (buffer_length_ == 64) {
            compress(buffer_.data());
            buffer_length_ = 0;
        }
    }

    while (size >= 64) {
        compress(data);
        data += 64;
        size -= 64;
    }

    if (size != 0) {
        std::memcpy(buffer_.data(), data, size);
        buffer_length_ = size;
    }
}

void Sha256::compress(const Byte block[64]) noexcept {
    std::array<std::uint32_t, 64> words{};
    for (std::size_t i = 0; i < 16; ++i) {
        words[i] = load_be32(block + i * 4);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t x15 = words[i - 15];
        const std::uint32_t x2 = words[i - 2];
        const std::uint32_t s0 = rotr(x15, 7) ^ rotr(x15, 18) ^ (x15 >> 3);
        const std::uint32_t s1 = rotr(x2, 17) ^ rotr(x2, 19) ^ (x2 >> 10);
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const std::uint32_t choice = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 = h + s1 + choice + kRoundConstants[i] + words[i];
        const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = s0 + majority;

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

std::array<Byte, 32> Sha256::finalize() noexcept {
    if (finalized_) {
        std::array<Byte, 32> digest{};
        for (std::size_t i = 0; i < 8; ++i) {
            store_be32(digest.data() + i * 4, state_[i]);
        }
        return digest;
    }

    const std::size_t padding_length = buffer_length_ < 56 ? 56 - buffer_length_
                                                           : 120 - buffer_length_;
    std::array<Byte, 128> padding{};
    padding[0] = 0x80;
    store_be64(padding.data() + padding_length, bit_length_);
    update(padding.data(), padding_length + 8);
    finalized_ = true;

    std::array<Byte, 32> digest{};
    for (std::size_t i = 0; i < 8; ++i) {
        store_be32(digest.data() + i * 4, state_[i]);
    }
    return digest;
}

std::array<Byte, 32> Sha256::hash(ByteView data) noexcept {
    Sha256 hasher;
    hasher.update(data);
    return hasher.finalize();
}

void hmac_sha256(ByteView key, ByteView message, Byte mac[32]) noexcept {
    std::array<Byte, 64> normalized_key{};
    if (key.size() > normalized_key.size()) {
        const auto digest = Sha256::hash(key);
        std::memcpy(normalized_key.data(), digest.data(), digest.size());
    } else if (!key.empty()) {
        std::memcpy(normalized_key.data(), key.data(), key.size());
    }

    std::array<Byte, 64> inner_pad{};
    std::array<Byte, 64> outer_pad{};
    for (std::size_t i = 0; i < 64; ++i) {
        inner_pad[i] = normalized_key[i] ^ 0x36;
        outer_pad[i] = normalized_key[i] ^ 0x5C;
    }

    Sha256 inner;
    inner.update(inner_pad.data(), inner_pad.size());
    inner.update(message);
    const auto inner_digest = inner.finalize();

    Sha256 outer;
    outer.update(outer_pad.data(), outer_pad.size());
    outer.update(inner_digest);
    const auto outer_digest = outer.finalize();
    std::memcpy(mac, outer_digest.data(), 32);
}

std::array<Byte, 32> hmac_sha256(ByteView key, ByteView message) noexcept {
    std::array<Byte, 32> mac{};
    hmac_sha256(key, message, mac.data());
    return mac;
}

std::array<Byte, 32> default_hmac_sha256_callback(ByteView key, ByteView message) noexcept {
    return hmac_sha256(key, message);
}

} // namespace teap
