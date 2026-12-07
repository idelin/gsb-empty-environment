#include "cbke/sha256.hpp"

#include <cstring>

namespace cbke {

namespace {

constexpr std::uint32_t K[64] = {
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

std::uint32_t rotr32(std::uint32_t value, unsigned int shift) {
    return (value >> shift) | (value << (32 - shift));
}

} // namespace

Sha256::Sha256() {
    state_[0] = 0x6a09e667u;
    state_[1] = 0xbb67ae85u;
    state_[2] = 0x3c6ef372u;
    state_[3] = 0xa54ff53au;
    state_[4] = 0x510e527fu;
    state_[5] = 0x9b05688cu;
    state_[6] = 0x1f83d9abu;
    state_[7] = 0x5be0cd19u;
    bit_length_ = 0;
    buffer_length_ = 0;
}

void Sha256::compress(const std::uint8_t block[64]) {
    std::uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = load_be32(block + 4 * i);
    }
    for (int i = 16; i < 64; ++i) {
        std::uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        std::uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (int i = 0; i < 64; ++i) {
        std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        std::uint32_t ch = (e & f) ^ (~e & g);
        std::uint32_t temp1 = h + s1 + ch + K[i] + w[i];
        std::uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        std::uint32_t temp2 = s0 + maj;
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
    bit_length_ += static_cast<std::uint64_t>(length) * 8ULL;

    if (buffer_length_ != 0) {
        std::size_t needed = 64 - buffer_length_;
        std::size_t take = length < needed ? length : needed;
        std::memcpy(buffer_ + buffer_length_, data, take);
        buffer_length_ += take;
        data += take;
        length -= take;
        if (buffer_length_ == 64) {
            compress(buffer_);
            buffer_length_ = 0;
        }
    }

    while (length >= 64) {
        compress(data);
        data += 64;
        length -= 64;
    }

    if (length != 0) {
        std::memcpy(buffer_, data, length);
        buffer_length_ = length;
    }
}

void Sha256::update(const Bytes& data) {
    update(data.data(), data.size());
}

void Sha256::final(std::uint8_t out[32]) {
    std::uint64_t bit_length = bit_length_;
    buffer_[buffer_length_] = 0x80u;
    if (buffer_length_ < 56) {
        std::memset(buffer_ + buffer_length_ + 1, 0, 55 - buffer_length_);
    } else {
        std::memset(buffer_ + buffer_length_ + 1, 0, 63 - buffer_length_);
        compress(buffer_);
        std::memset(buffer_, 0, 56);
    }

    store_be64(buffer_ + 56, bit_length);
    compress(buffer_);

    for (int i = 0; i < 8; ++i) {
        store_be32(out + 4 * i, state_[i]);
    }
}

Bytes Sha256::digest() {
    Bytes out(32);
    final(out.data());
    return out;
}

Bytes Sha256::hash(const std::uint8_t* data, std::size_t length) {
    Sha256 hasher;
    hasher.update(data, length);
    return hasher.digest();
}

Bytes Sha256::hash(const Bytes& data) {
    return hash(data.data(), data.size());
}

Bytes sha256(const std::uint8_t* data, std::size_t length) {
    return Sha256::hash(data, length);
}

Bytes sha256(const Bytes& data) {
    return Sha256::hash(data);
}

} // namespace cbke
