#include "pana/sha256.hpp"

#include <cstring>

namespace pana {

namespace {

std::uint32_t rotr(std::uint32_t value, unsigned int amount) {
    return (value >> amount) | (value << (32u - amount));
}

constexpr std::uint32_t K256[64] = {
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

}  // namespace

Sha256::Sha256() {
    state_ = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
              0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
}

void Sha256::compress(const Byte* block) {
    std::uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = readBe32(block + i * 4);
    }
    for (int i = 16; i < 64; ++i) {
        std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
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
        std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        std::uint32_t ch = (e & f) ^ ((~e) & g);
        std::uint32_t temp1 = h + s1 + ch + K256[i] + w[i];
        std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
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
    totalLength_ += length;
    while (length > 0) {
        std::size_t take = std::min(length, SHA256_BLOCK_SIZE - bufferLength_);
        std::memcpy(buffer_ + bufferLength_, data, take);
        bufferLength_ += take;
        data += take;
        length -= take;
        if (bufferLength_ == SHA256_BLOCK_SIZE) {
            compress(buffer_);
            bufferLength_ = 0;
        }
    }
}

std::array<Byte, SHA256_DIGEST_SIZE> Sha256::finalize() {
    const std::uint64_t bitLength = totalLength_ * 8u;
    buffer_[bufferLength_++] = 0x80;
    if (bufferLength_ > 56) {
        while (bufferLength_ < SHA256_BLOCK_SIZE) {
            buffer_[bufferLength_++] = 0x00;
        }
        compress(buffer_);
        bufferLength_ = 0;
    }
    while (bufferLength_ < 56) {
        buffer_[bufferLength_++] = 0x00;
    }
    for (int i = 7; i >= 0; --i) {
        buffer_[bufferLength_++] = static_cast<Byte>((bitLength >> (8 * i)) & 0xFFu);
    }
    compress(buffer_);

    std::array<Byte, SHA256_DIGEST_SIZE> digest{};
    for (int i = 0; i < 8; ++i) {
        digest[i * 4 + 0] = static_cast<Byte>((state_[i] >> 24) & 0xFFu);
        digest[i * 4 + 1] = static_cast<Byte>((state_[i] >> 16) & 0xFFu);
        digest[i * 4 + 2] = static_cast<Byte>((state_[i] >> 8) & 0xFFu);
        digest[i * 4 + 3] = static_cast<Byte>(state_[i] & 0xFFu);
    }

    // Reset for reuse.
    state_ = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
              0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    bufferLength_ = 0;
    totalLength_ = 0;
    return digest;
}

Bytes Sha256::hash(const Byte* data, std::size_t length) {
    Sha256 hasher;
    hasher.update(data, length);
    auto digest = hasher.finalize();
    return Bytes(digest.begin(), digest.end());
}

Bytes sha256(const Bytes& data) {
    return Sha256::hash(data.data(), data.size());
}

Bytes sha256(const Byte* data, std::size_t length) {
    return Sha256::hash(data, length);
}

Bytes hmacSha256(const Bytes& key, const Byte* message, std::size_t messageLength) {
    Bytes normalizedKey = key;
    if (normalizedKey.size() > SHA256_BLOCK_SIZE) {
        normalizedKey = sha256(normalizedKey);
    }
    normalizedKey.resize(SHA256_BLOCK_SIZE, 0x00);

    Byte ipad[SHA256_BLOCK_SIZE];
    Byte opad[SHA256_BLOCK_SIZE];
    for (std::size_t i = 0; i < SHA256_BLOCK_SIZE; ++i) {
        ipad[i] = static_cast<Byte>(normalizedKey[i] ^ 0x36);
        opad[i] = static_cast<Byte>(normalizedKey[i] ^ 0x5C);
    }

    Sha256 inner;
    inner.update(ipad, SHA256_BLOCK_SIZE);
    inner.update(message, messageLength);
    auto innerDigest = inner.finalize();

    Sha256 outer;
    outer.update(opad, SHA256_BLOCK_SIZE);
    outer.update(innerDigest.begin(), innerDigest.size());
    auto outerDigest = outer.finalize();
    return Bytes(outerDigest.begin(), outerDigest.end());
}

Bytes hmacSha256(const Bytes& key, const Bytes& message) {
    return hmacSha256(key, message.data(), message.size());
}

Bytes prfPlusHmacSha256(const Bytes& key, const Bytes& seed, std::size_t outputLength) {
    Bytes output;
    output.reserve(outputLength + SHA256_DIGEST_SIZE);
    Bytes previous;
    std::uint8_t counter = 1;
    while (output.size() < outputLength) {
        Bytes input;
        input.reserve(previous.size() + seed.size() + 1);
        input.insert(input.end(), previous.begin(), previous.end());
        input.insert(input.end(), seed.begin(), seed.end());
        input.push_back(counter);
        previous = hmacSha256(key, input);
        output.insert(output.end(), previous.begin(), previous.end());
        ++counter;
        if (counter == 0) {
            // 255 blocks * 32 bytes is far beyond any PANA key requirement.
            throw PanaException(PanaError::CryptoFailure, "PRF+ output length too large");
        }
    }
    output.resize(outputLength);
    return output;
}

}  // namespace pana
