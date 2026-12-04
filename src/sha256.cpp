#include "ldacs/sha256.hpp"

#include <algorithm>
#include <cstring>

namespace ldacs {

namespace {

constexpr uint32_t kRoundConstants[64] = {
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
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

inline uint32_t rotateRight(uint32_t value, unsigned int bits) {
    return (value >> bits) | (value << (32u - bits));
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
}

void Sha256::compress(const uint8_t* block) {
    uint32_t words[64];
    for (int i = 0; i < 16; ++i) {
        words[i] = (static_cast<uint32_t>(block[4 * i]) << 24) |
                   (static_cast<uint32_t>(block[4 * i + 1]) << 16) |
                   (static_cast<uint32_t>(block[4 * i + 2]) << 8) |
                   static_cast<uint32_t>(block[4 * i + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t sigma0 = rotateRight(words[i - 15], 7) ^
                          rotateRight(words[i - 15], 18) ^
                          (words[i - 15] >> 3);
        uint32_t sigma1 = rotateRight(words[i - 2], 17) ^
                          rotateRight(words[i - 2], 19) ^
                          (words[i - 2] >> 10);
        words[i] = words[i - 16] + sigma0 + words[i - 7] + sigma1;
    }

    uint32_t a = state_[0];
    uint32_t b = state_[1];
    uint32_t c = state_[2];
    uint32_t d = state_[3];
    uint32_t e = state_[4];
    uint32_t f = state_[5];
    uint32_t g = state_[6];
    uint32_t h = state_[7];

    for (int i = 0; i < 64; ++i) {
        uint32_t bigSigma1 = rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
        uint32_t choose = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + bigSigma1 + choose + kRoundConstants[i] + words[i];
        uint32_t bigSigma0 = rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
        uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = bigSigma0 + majority;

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

void Sha256::update(const uint8_t* data, size_t length) {
    bitLength_ += static_cast<uint64_t>(length) * 8u;

    while (length > 0) {
        size_t take = std::min(length, size_t{64} - bufferLength_);
        std::memcpy(buffer_ + bufferLength_, data, take);
        bufferLength_ += take;
        data += take;
        length -= take;
        if (bufferLength_ == 64) {
            compress(buffer_);
            bufferLength_ = 0;
        }
    }
}

void Sha256::finish(uint8_t output[32]) {
    const uint64_t totalBits = bitLength_;

    buffer_[bufferLength_++] = 0x80;
    if (bufferLength_ > 56) {
        while (bufferLength_ < 64) {
            buffer_[bufferLength_++] = 0x00;
        }
        compress(buffer_);
        bufferLength_ = 0;
    }
    while (bufferLength_ < 56) {
        buffer_[bufferLength_++] = 0x00;
    }
    for (int i = 7; i >= 0; --i) {
        buffer_[bufferLength_++] = static_cast<uint8_t>((totalBits >> (i * 8)) & 0xFFu);
    }
    compress(buffer_);

    for (int i = 0; i < 8; ++i) {
        output[4 * i] = static_cast<uint8_t>((state_[i] >> 24) & 0xFFu);
        output[4 * i + 1] = static_cast<uint8_t>((state_[i] >> 16) & 0xFFu);
        output[4 * i + 2] = static_cast<uint8_t>((state_[i] >> 8) & 0xFFu);
        output[4 * i + 3] = static_cast<uint8_t>(state_[i] & 0xFFu);
    }
}

std::array<uint8_t, 32> Sha256::hash32(const uint8_t* data, size_t length) {
    Sha256 hasher;
    hasher.update(data, length);
    std::array<uint8_t, 32> digest{};
    hasher.finish(digest.data());
    return digest;
}

Bytes Sha256::hashBytes(const uint8_t* data, size_t length) {
    std::array<uint8_t, 32> digest = hash32(data, length);
    return Bytes(digest.begin(), digest.end());
}

std::array<uint8_t, 32> Sha256::hash32(const Bytes& data) {
    return hash32(data.empty() ? nullptr : data.data(), data.size());
}

Bytes Sha256::hashBytes(const Bytes& data) {
    return hashBytes(data.empty() ? nullptr : data.data(), data.size());
}

std::array<uint8_t, 32> sha256(const uint8_t* data, size_t length) {
    return Sha256::hash32(data, length);
}

Bytes sha256Bytes(const Bytes& data) {
    return Sha256::hashBytes(data.empty() ? nullptr : data.data(), data.size());
}

} // namespace ldacs
