#include "someipsec/sha256.hpp"

#include <cstring>

#include "someipsec/codec.hpp"

namespace someipsec {
namespace {

constexpr std::array<std::uint32_t, 64> kConstants = {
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
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

constexpr std::array<std::uint32_t, 8> kInitialHash = {
    0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
    0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};

std::uint32_t rotr(std::uint32_t value, unsigned amount) noexcept {
    return (value >> amount) | (value << (32U - amount));
}

}  // namespace

Sha256::Sha256() noexcept
    : state_(kInitialHash),
      buffered_(0),
      totalLength_(0),
      finished_(false) {}

void Sha256::compress(const Byte block[64]) noexcept {
    std::array<std::uint32_t, 64> words{};
    for (std::size_t i = 0; i < 16; ++i) {
        words[i] = readU32(block + (i * 4U));
    }
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t s0 =
            rotr(words[i - 15], 7) ^ rotr(words[i - 15], 18) ^
            (words[i - 15] >> 3);
        const std::uint32_t s1 =
            rotr(words[i - 2], 17) ^ rotr(words[i - 2], 19) ^
            (words[i - 2] >> 10);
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
        const std::uint32_t ch = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 = h + s1 + ch + kConstants[i] + words[i];
        const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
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

void Sha256::update(const Byte* data, std::size_t size) noexcept {
    if (finished_ || size == 0) {
        return;
    }
    totalLength_ += static_cast<std::uint64_t>(size);

    while (size > 0) {
        const std::size_t capacity = buffer_.size() - buffered_;
        const std::size_t copied = size < capacity ? size : capacity;
        std::memcpy(buffer_.data() + buffered_, data, copied);
        buffered_ += copied;
        data += copied;
        size -= copied;

        if (buffered_ == buffer_.size()) {
            compress(buffer_.data());
            buffered_ = 0;
        }
    }
}

Sha256Digest Sha256::finish() noexcept {
    if (!finished_) {
        const std::uint64_t bitLength = totalLength_ * 8U;

        // Append the mandatory 0x80 byte, pad with zeros, and finish with the
        // 64-bit big-endian message length.
        const Byte terminator = 0x80;
        update(&terminator, 1);

        constexpr Byte kZero = 0;
        while (buffered_ != 56U) {
            update(&kZero, 1);
        }

        std::array<Byte, 8> lengthBytes{};
        for (int i = 7; i >= 0; --i) {
            lengthBytes[static_cast<std::size_t>(i)] =
                static_cast<Byte>(bitLength >> ((7 - i) * 8));
        }
        update(lengthBytes.data(), lengthBytes.size());
        finished_ = true;
    }

    Sha256Digest digest{};
    for (std::size_t i = 0; i < state_.size(); ++i) {
        writeU32(digest.data() + (i * 4U), state_[i]);
    }
    return digest;
}

Sha256Digest Sha256::hash(const Byte* data, std::size_t size) noexcept {
    Sha256 hasher;
    hasher.update(data, size);
    return hasher.finish();
}

}  // namespace someipsec
