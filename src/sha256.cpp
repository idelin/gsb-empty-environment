#include "luks2_guard/sha256.hpp"

#include <cstring>

namespace luks2guard {

namespace {

constexpr std::array<std::uint32_t, 64> kRoundConstants = {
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

constexpr std::uint32_t rotateRight(std::uint32_t value, unsigned int count) noexcept {
    return (value >> count) | (value << (32U - count));
}

} // namespace

Sha256::Sha256() noexcept {
    reset();
}

void Sha256::reset() noexcept {
    state_ = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
              0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
    bit_length_ = 0;
    buffer_.fill(0);
    buffer_length_ = 0;
}

void Sha256::update(const std::uint8_t* data, std::size_t length) noexcept {
    if (data == nullptr || length == 0) {
        return;
    }
    bit_length_ += static_cast<std::uint64_t>(length) * 8U;

    std::size_t offset = 0;

    if (buffer_length_ != 0) {
        std::size_t take = 64U - buffer_length_;
        if (take > length) {
            take = length;
        }
        std::memcpy(buffer_.data() + buffer_length_, data, take);
        buffer_length_ += take;
        offset += take;
        if (buffer_length_ == 64U) {
            processBlock(buffer_.data());
            buffer_length_ = 0;
        }
    }

    while (offset + 64U <= length) {
        processBlock(data + offset);
        offset += 64U;
    }

    if (offset < length) {
        const std::size_t remaining = length - offset;
        std::memcpy(buffer_.data(), data + offset, remaining);
        buffer_length_ = remaining;
    }
}

void Sha256::update(const std::vector<std::uint8_t>& data) noexcept {
    update(data.data(), data.size());
}

void Sha256::update(const std::string& data) noexcept {
    update(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
}

std::array<std::uint8_t, 32> Sha256::finalize() noexcept {
    const std::uint64_t total_bit_length = bit_length_;

    buffer_[buffer_length_] = 0x80U;

    if (buffer_length_ < 56U) {
        for (std::size_t i = buffer_length_ + 1U; i < 56U; ++i) {
            buffer_[i] = 0;
        }
    } else {
        for (std::size_t i = buffer_length_ + 1U; i < 64U; ++i) {
            buffer_[i] = 0;
        }
        processBlock(buffer_.data());
        buffer_.fill(0);
    }

    for (unsigned int i = 0; i < 8U; ++i) {
        const unsigned int shift = 56U - (i * 8U);
        buffer_[56U + i] =
            static_cast<std::uint8_t>((total_bit_length >> shift) & 0xffULL);
    }

    processBlock(buffer_.data());

    std::array<std::uint8_t, 32> digest{};
    for (unsigned int i = 0; i < 8U; ++i) {
        digest[i * 4U] =
            static_cast<std::uint8_t>((state_[i] >> 24) & 0xffU);
        digest[i * 4U + 1U] =
            static_cast<std::uint8_t>((state_[i] >> 16) & 0xffU);
        digest[i * 4U + 2U] =
            static_cast<std::uint8_t>((state_[i] >> 8) & 0xffU);
        digest[i * 4U + 3U] =
            static_cast<std::uint8_t>(state_[i] & 0xffU);
    }

    reset();
    return digest;
}

void Sha256::processBlock(const std::uint8_t* block) noexcept {
    std::uint32_t words[64];

    for (unsigned int i = 0; i < 16U; ++i) {
        words[i] =
            (static_cast<std::uint32_t>(block[i * 4U]) << 24) |
            (static_cast<std::uint32_t>(block[i * 4U + 1U]) << 16) |
            (static_cast<std::uint32_t>(block[i * 4U + 2U]) << 8) |
            static_cast<std::uint32_t>(block[i * 4U + 3U]);
    }

    for (unsigned int i = 16U; i < 64U; ++i) {
        const std::uint32_t x15 = words[i - 15U];
        const std::uint32_t x2 = words[i - 2U];
        const std::uint32_t sigma0 =
            rotateRight(x15, 7U) ^ rotateRight(x15, 18U) ^ (x15 >> 3);
        const std::uint32_t sigma1 =
            rotateRight(x2, 17U) ^ rotateRight(x2, 19U) ^ (x2 >> 10);
        words[i] = words[i - 16U] + sigma0 + words[i - 7U] + sigma1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (unsigned int i = 0; i < 64U; ++i) {
        const std::uint32_t big_sigma1 =
            rotateRight(e, 6U) ^ rotateRight(e, 11U) ^ rotateRight(e, 25U);
        const std::uint32_t choose = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 = h + big_sigma1 + choose + kRoundConstants[i] + words[i];
        const std::uint32_t big_sigma0 =
            rotateRight(a, 2U) ^ rotateRight(a, 13U) ^ rotateRight(a, 22U);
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

std::array<std::uint8_t, 32> sha256(const std::uint8_t* data, std::size_t length) noexcept {
    Sha256 hasher;
    hasher.update(data, length);
    return hasher.finalize();
}

std::array<std::uint8_t, 32> sha256Bytes(const std::vector<std::uint8_t>& data) noexcept {
    return sha256(data.data(), data.size());
}

std::array<std::uint8_t, 32> sha256String(const std::string& data) noexcept {
    return sha256(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
}

bool constantTimeEqual(const std::uint8_t* left, const std::uint8_t* right,
                       std::size_t length) noexcept {
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference = static_cast<std::uint8_t>(
            difference | static_cast<std::uint8_t>(left[i] ^ right[i]));
    }
    return difference == 0;
}

} // namespace luks2guard
