#include "bacnet/clause24/sha256.hpp"

#include <cstring>

namespace bacnet::clause24 {

namespace {

constexpr std::uint32_t kK[64] = {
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

inline std::uint32_t rotr32(std::uint32_t value, unsigned shift) {
    return (value >> shift) | (value << (32u - shift));
}

} // namespace

Sha256::Sha256() { reset(); }

void Sha256::reset() {
    state_[0] = 0x6a09e667u;
    state_[1] = 0xbb67ae85u;
    state_[2] = 0x3c6ef372u;
    state_[3] = 0xa54ff53au;
    state_[4] = 0x510e527fu;
    state_[5] = 0x9b05688cu;
    state_[6] = 0x1f83d9abu;
    state_[7] = 0x5be0cd19u;
    bitLength_ = 0;
    bufferLength_ = 0;
}

void Sha256::compress(const Byte block[64]) {
    std::uint32_t w[64];
    for (unsigned i = 0; i < 16; ++i) {
        w[i] = (static_cast<std::uint32_t>(block[4 * i]) << 24) |
               (static_cast<std::uint32_t>(block[4 * i + 1]) << 16) |
               (static_cast<std::uint32_t>(block[4 * i + 2]) << 8) |
               static_cast<std::uint32_t>(block[4 * i + 3]);
    }
    for (unsigned i = 16; i < 64; ++i) {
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

    for (unsigned i = 0; i < 64; ++i) {
        std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        std::uint32_t ch = (e & f) ^ ((~e) & g);
        std::uint32_t temp1 = h + s1 + ch + kK[i] + w[i];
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

void Sha256::update(const Byte* data, std::size_t length) {
    bitLength_ += static_cast<std::uint64_t>(length) * 8u;

    if (bufferLength_ != 0) {
        std::size_t needed = 64 - bufferLength_;
        std::size_t take = length < needed ? length : needed;
        std::memcpy(buffer_ + bufferLength_, data, take);
        bufferLength_ += take;
        data += take;
        length -= take;
        if (bufferLength_ == 64) {
            compress(buffer_);
            bufferLength_ = 0;
        }
    }

    while (length >= 64) {
        compress(data);
        data += 64;
        length -= 64;
    }

    if (length != 0) {
        std::memcpy(buffer_, data, length);
        bufferLength_ = length;
    }
}

std::array<Byte, 32> Sha256::finalize() {
    const std::uint64_t totalBits = bitLength_;

    buffer_[bufferLength_++] = 0x80u;
    if (bufferLength_ > 56) {
        while (bufferLength_ < 64) {
            buffer_[bufferLength_++] = 0;
        }
        compress(buffer_);
        bufferLength_ = 0;
    }
    while (bufferLength_ < 56) {
        buffer_[bufferLength_++] = 0;
    }

    for (int i = 7; i >= 0; --i) {
        buffer_[bufferLength_++] =
            static_cast<Byte>((totalBits >> (static_cast<unsigned>(i) * 8u)) & 0xFFu);
    }
    compress(buffer_);

    std::array<Byte, 32> digest{};
    for (unsigned i = 0; i < 8; ++i) {
        digest[4 * i] = static_cast<Byte>((state_[i] >> 24) & 0xFFu);
        digest[4 * i + 1] = static_cast<Byte>((state_[i] >> 16) & 0xFFu);
        digest[4 * i + 2] = static_cast<Byte>((state_[i] >> 8) & 0xFFu);
        digest[4 * i + 3] = static_cast<Byte>(state_[i] & 0xFFu);
    }
    reset();
    return digest;
}

std::array<Byte, 32> sha256(const Byte* data, std::size_t length) {
    Sha256 hasher;
    hasher.update(data, length);
    return hasher.finalize();
}

std::array<Byte, 32> sha256(const Bytes& data) {
    return sha256(data.data(), data.size());
}

} // namespace bacnet::clause24
