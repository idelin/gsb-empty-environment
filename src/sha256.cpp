#include "peauth/sha256.hpp"

#include <cstring>

namespace peauth {

namespace {

constexpr std::uint32_t kInitialHash[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};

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

inline std::uint32_t rotateRight(std::uint32_t value, unsigned int count) noexcept {
    return (value >> count) | (value << (32u - count));
}

}  // namespace

Sha256::Sha256() noexcept {
    reset();
}

void Sha256::reset() noexcept {
    for (unsigned int i = 0; i < 8; ++i) {
        state_[i] = kInitialHash[i];
    }
    bit_length_ = 0;
    buffer_length_ = 0;
}

void Sha256::update(const std::uint8_t* data, std::size_t length) noexcept {
    if (data == nullptr || length == 0) {
        return;
    }

    bit_length_ += static_cast<std::uint64_t>(length) * UINT64_C(8);

    if (buffer_length_ != 0) {
        const std::size_t needed = 64u - buffer_length_;
        const std::size_t taken = length < needed ? length : needed;
        std::memcpy(buffer_ + buffer_length_, data, taken);
        buffer_length_ += taken;
        data += taken;
        length -= taken;
        if (buffer_length_ == 64u) {
            compressBlock(buffer_);
            buffer_length_ = 0;
        }
    }

    while (length >= 64u) {
        compressBlock(data);
        data += 64;
        length -= 64;
    }

    if (length != 0) {
        std::memcpy(buffer_, data, length);
        buffer_length_ = length;
    }
}

void Sha256::update(const std::vector<std::uint8_t>& data) noexcept {
    update(data.empty() ? nullptr : data.data(), data.size());
}

Sha256::Digest Sha256::finalize() noexcept {
    const std::uint64_t total_bit_length = bit_length_;

    buffer_[buffer_length_++] = 0x80u;
    if (buffer_length_ > 56u) {
        while (buffer_length_ < 64u) {
            buffer_[buffer_length_++] = 0u;
        }
        compressBlock(buffer_);
        buffer_length_ = 0;
    }
    while (buffer_length_ < 56u) {
        buffer_[buffer_length_++] = 0u;
    }

    for (int byte_index = 7; byte_index >= 0; --byte_index) {
        const unsigned int shift = static_cast<unsigned int>(byte_index) * 8u;
        buffer_[buffer_length_++] =
            static_cast<std::uint8_t>((total_bit_length >> shift) & UINT64_C(0xff));
    }

    compressBlock(buffer_);

    Digest digest{};
    for (unsigned int word = 0; word < 8; ++word) {
        const std::size_t base = static_cast<std::size_t>(word) * 4u;
        digest[base + 0] = static_cast<std::uint8_t>((state_[word] >> 24) & 0xffu);
        digest[base + 1] = static_cast<std::uint8_t>((state_[word] >> 16) & 0xffu);
        digest[base + 2] = static_cast<std::uint8_t>((state_[word] >> 8) & 0xffu);
        digest[base + 3] = static_cast<std::uint8_t>(state_[word] & 0xffu);
    }

    reset();
    return digest;
}

Sha256::Digest Sha256::hash(const std::uint8_t* data, std::size_t length) noexcept {
    Sha256 hasher;
    hasher.update(data, length);
    return hasher.finalize();
}

Sha256::Digest Sha256::hash(const std::vector<std::uint8_t>& data) noexcept {
    return hash(data.empty() ? nullptr : data.data(), data.size());
}

void Sha256::compressBlock(const std::uint8_t* block) noexcept {
    std::uint32_t words[64];

    for (unsigned int i = 0; i < 16; ++i) {
        const std::size_t offset = static_cast<std::size_t>(i) * 4u;
        words[i] =
            (static_cast<std::uint32_t>(block[offset + 0]) << 24) |
            (static_cast<std::uint32_t>(block[offset + 1]) << 16) |
            (static_cast<std::uint32_t>(block[offset + 2]) << 8) |
            static_cast<std::uint32_t>(block[offset + 3]);
    }

    for (unsigned int i = 16; i < 64; ++i) {
        const std::uint32_t x15 = words[i - 15];
        const std::uint32_t x2 = words[i - 2];
        const std::uint32_t sigma0 =
            rotateRight(x15, 7) ^ rotateRight(x15, 18) ^ (x15 >> 3);
        const std::uint32_t sigma1 =
            rotateRight(x2, 17) ^ rotateRight(x2, 19) ^ (x2 >> 10);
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

    for (unsigned int i = 0; i < 64; ++i) {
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

bool constantTimeEqual(const std::uint8_t* lhs, const std::uint8_t* rhs,
                       std::size_t length) noexcept {
    if (lhs == nullptr || rhs == nullptr) {
        return length == 0;
    }
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference = static_cast<std::uint8_t>(
            difference | static_cast<std::uint8_t>(lhs[i] ^ rhs[i]));
    }
    return difference == 0;
}

std::string digestToHex(const Sha256::Digest& digest) {
    static const char kHexDigits[] = "0123456789abcdef";
    std::string hex;
    hex.resize(digest.size() * 2u);
    for (std::size_t i = 0; i < digest.size(); ++i) {
        hex[i * 2u + 0u] = kHexDigits[digest[i] >> 4];
        hex[i * 2u + 1u] = kHexDigits[digest[i] & 0x0Fu];
    }
    return hex;
}

}  // namespace peauth
