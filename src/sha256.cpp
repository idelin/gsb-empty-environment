#include "simcrypt/sha256.hpp"

#include <cstring>

#include "simcrypt/byte_io.hpp"

namespace simcrypt::sha256 {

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

inline std::uint32_t rotateRight(std::uint32_t value, unsigned shift) noexcept {
    return (value >> shift) | (value << (32u - shift));
}

}  // namespace

Hasher::Hasher() {
    reset();
}

void Hasher::reset() {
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

void Hasher::compressBlock(const std::uint8_t block[BLOCK_SIZE]) {
    std::uint32_t words[64];
    for (unsigned i = 0; i < 16; ++i) {
        words[i] = readBeU32(block + i * 4);
    }
    for (unsigned i = 16; i < 64; ++i) {
        const std::uint32_t w15 = words[i - 15];
        const std::uint32_t w2 = words[i - 2];
        const std::uint32_t sigma0 =
            rotateRight(w15, 7) ^ rotateRight(w15, 18) ^ (w15 >> 3);
        const std::uint32_t sigma1 =
            rotateRight(w2, 17) ^ rotateRight(w2, 19) ^ (w2 >> 10);
        words[i] = words[i - 16] + sigma0 + words[i - 7] + sigma1;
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
        const std::uint32_t big_sigma1 =
            rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
        const std::uint32_t choose = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 = h + big_sigma1 + choose +
                                    kRoundConstants[i] + words[i];
        const std::uint32_t big_sigma0 =
            rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
        const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = big_sigma0 + majority;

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

void Hasher::update(const std::uint8_t* data, std::size_t length) {
    if (data == nullptr || length == 0) {
        return;
    }
    bit_length_ += static_cast<std::uint64_t>(length) * 8u;

    if (buffer_length_ > 0) {
        const std::size_t needed = BLOCK_SIZE - buffer_length_;
        const std::size_t copied = length < needed ? length : needed;
        std::memcpy(buffer_ + buffer_length_, data, copied);
        buffer_length_ += copied;
        data += copied;
        length -= copied;
        if (buffer_length_ == BLOCK_SIZE) {
            compressBlock(buffer_);
            buffer_length_ = 0;
        }
    }

    while (length >= BLOCK_SIZE) {
        compressBlock(data);
        data += BLOCK_SIZE;
        length -= BLOCK_SIZE;
    }

    if (length > 0) {
        std::memcpy(buffer_, data, length);
        buffer_length_ = length;
    }
}

void Hasher::finalize(std::uint8_t out[DIGEST_SIZE]) {
    const std::uint64_t bit_length = bit_length_;

    buffer_[buffer_length_++] = 0x80u;
    if (buffer_length_ > 56) {
        while (buffer_length_ < BLOCK_SIZE) {
            buffer_[buffer_length_++] = 0x00u;
        }
        compressBlock(buffer_);
        buffer_length_ = 0;
    }
    while (buffer_length_ < 56) {
        buffer_[buffer_length_++] = 0x00u;
    }

    for (int shift = 56; shift >= 0; shift -= 8) {
        buffer_[buffer_length_++] =
            static_cast<std::uint8_t>((bit_length >> shift) & 0xFFu);
    }
    compressBlock(buffer_);

    for (unsigned i = 0; i < 8; ++i) {
        writeBeU32(out + i * 4, state_[i]);
    }
}

Bytes Hasher::digest() {
    Bytes result(DIGEST_SIZE);
    finalize(result.data());
    return result;
}

Bytes hash(const std::uint8_t* data, std::size_t length) {
    Hasher hasher;
    hasher.update(data, length);
    return hasher.digest();
}

Bytes hash(const Bytes& data) {
    return hash(data.empty() ? nullptr : data.data(), data.size());
}

void hashInto(const std::uint8_t* data, std::size_t length,
              std::uint8_t out[DIGEST_SIZE]) {
    Hasher hasher;
    hasher.update(data, length);
    hasher.finalize(out);
}

}  // namespace simcrypt::sha256
