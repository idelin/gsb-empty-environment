#include "tpm2nv/sha256.hpp"

#include <cstring>

namespace tpm2nv {

namespace {

constexpr std::uint32_t kRoundConstants[64] = {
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

constexpr std::uint32_t kInitialHash[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};

inline std::uint32_t rotr(std::uint32_t value, unsigned int shift) {
    return (value >> shift) | (value << ((32u - shift) & 31u));
}

} // namespace

Sha256::Sha256() {
    reset();
}

void Sha256::reset() {
    for (std::size_t i = 0; i < 8u; ++i) {
        state_[i] = kInitialHash[i];
    }
    std::memset(buffer_, 0, sizeof(buffer_));
    totalLength_ = 0u;
    buffered_ = 0u;
}

void Sha256::compress(const std::uint8_t block[64]) {
    std::uint32_t words[64];
    for (std::size_t i = 0u; i < 16u; ++i) {
        const std::size_t offset = i * 4u;
        words[i] = (static_cast<std::uint32_t>(block[offset]) << 24) |
                   (static_cast<std::uint32_t>(block[offset + 1u]) << 16) |
                   (static_cast<std::uint32_t>(block[offset + 2u]) << 8) |
                   static_cast<std::uint32_t>(block[offset + 3u]);
    }
    for (std::size_t i = 16u; i < 64u; ++i) {
        const std::uint32_t s0 = rotr(words[i - 15u], 7u) ^
                                 rotr(words[i - 15u], 18u) ^
                                 (words[i - 15u] >> 3u);
        const std::uint32_t s1 = rotr(words[i - 2u], 17u) ^
                                 rotr(words[i - 2u], 19u) ^
                                 (words[i - 2u] >> 10u);
        words[i] = words[i - 16u] + s0 + words[i - 7u] + s1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (std::size_t i = 0u; i < 64u; ++i) {
        const std::uint32_t s1 = rotr(e, 6u) ^ rotr(e, 11u) ^ rotr(e, 25u);
        const std::uint32_t ch = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 = h + s1 + ch + kRoundConstants[i] + words[i];
        const std::uint32_t s0 = rotr(a, 2u) ^ rotr(a, 13u) ^ rotr(a, 22u);
        const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = s0 + maj;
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
    totalLength_ += static_cast<std::uint64_t>(length);
    std::size_t remaining = length;
    std::size_t cursor = 0u;
    if (buffered_ > 0u) {
        while (buffered_ < 64u && remaining > 0u) {
            buffer_[buffered_] = data[cursor];
            ++buffered_;
            ++cursor;
            --remaining;
        }
        if (buffered_ == 64u) {
            compress(buffer_);
            buffered_ = 0u;
        }
    }
    while (remaining >= 64u) {
        compress(data + cursor);
        cursor += 64u;
        remaining -= 64u;
    }
    while (remaining > 0u) {
        buffer_[buffered_] = data[cursor];
        ++buffered_;
        ++cursor;
        --remaining;
    }
}

Digest Sha256::finish() {
    const std::uint64_t bitLength = totalLength_ * 8u;
    const std::uint8_t padMarker = 0x80u;
    update(&padMarker, 1u);
    std::uint8_t zero = 0u;
    while (buffered_ != 56u) {
        update(&zero, 1u);
    }
    std::uint8_t lengthBytes[8];
    for (std::size_t i = 0u; i < 8u; ++i) {
        const unsigned int shift =
            static_cast<unsigned int>((7u - i) * 8u);
        lengthBytes[i] =
            static_cast<std::uint8_t>((bitLength >> shift) & 0xffu);
    }
    update(lengthBytes, 8u);

    Digest digest{};
    for (std::size_t i = 0u; i < 8u; ++i) {
        digest[i * 4u] =
            static_cast<std::uint8_t>((state_[i] >> 24) & 0xffu);
        digest[i * 4u + 1u] =
            static_cast<std::uint8_t>((state_[i] >> 16) & 0xffu);
        digest[i * 4u + 2u] =
            static_cast<std::uint8_t>((state_[i] >> 8) & 0xffu);
        digest[i * 4u + 3u] =
            static_cast<std::uint8_t>(state_[i] & 0xffu);
    }
    reset();
    return digest;
}

Digest Sha256::hash(const std::uint8_t* data, std::size_t length) {
    Sha256 engine;
    engine.update(data, length);
    return engine.finish();
}

void Sha256::putU16(std::uint16_t value) {
    std::uint8_t encoded[2];
    encoded[0] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    encoded[1] = static_cast<std::uint8_t>(value & 0xffu);
    update(encoded, sizeof(encoded));
}

void Sha256::putU32(std::uint32_t value) {
    std::uint8_t encoded[4];
    for (std::size_t i = 0u; i < 4u; ++i) {
        const unsigned int shift =
            static_cast<unsigned int>((3u - i) * 8u);
        encoded[i] = static_cast<std::uint8_t>((value >> shift) & 0xffu);
    }
    update(encoded, sizeof(encoded));
}

void Sha256::putU64(std::uint64_t value) {
    std::uint8_t encoded[8];
    for (std::size_t i = 0u; i < 8u; ++i) {
        const unsigned int shift =
            static_cast<unsigned int>((7u - i) * 8u);
        encoded[i] = static_cast<std::uint8_t>((value >> shift) & 0xffu);
    }
    update(encoded, sizeof(encoded));
}

void Sha256::putBytes(const std::uint8_t* data, std::size_t length) {
    update(data, length);
}

Digest hmacSha256(const std::uint8_t* key, std::size_t keyLength,
                  const std::uint8_t* message, std::size_t messageLength) {
    std::uint8_t normalizedKey[64]{};
    if (keyLength > 64u) {
        const Digest longKeyHash = Sha256::hash(key, keyLength);
        std::memcpy(normalizedKey, longKeyHash.data(), longKeyHash.size());
    } else if (keyLength > 0u) {
        std::memcpy(normalizedKey, key, keyLength);
    }

    std::uint8_t innerPad[64];
    std::uint8_t outerPad[64];
    for (std::size_t i = 0u; i < 64u; ++i) {
        innerPad[i] = static_cast<std::uint8_t>(normalizedKey[i] ^ 0x36u);
        outerPad[i] = static_cast<std::uint8_t>(normalizedKey[i] ^ 0x5cu);
    }

    Sha256 inner;
    inner.update(innerPad, sizeof(innerPad));
    inner.update(message, messageLength);
    const Digest innerDigest = inner.finish();

    Sha256 outer;
    outer.update(outerPad, sizeof(outerPad));
    outer.update(innerDigest.data(), innerDigest.size());
    return outer.finish();
}

bool constantTimeEquals(const std::uint8_t* a, const std::uint8_t* b,
                        std::size_t length) {
    std::uint8_t difference = 0u;
    for (std::size_t i = 0u; i < length; ++i) {
        difference = static_cast<std::uint8_t>(difference | (a[i] ^ b[i]));
    }
    return difference == 0u;
}

} // namespace tpm2nv
