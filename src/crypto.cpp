#include "zrtp/crypto.hpp"

#include <algorithm>
#include <cstring>

namespace zrtp {

namespace {

constexpr std::uint32_t kSha256RoundConstants[64] = {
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

inline std::uint32_t rotr(std::uint32_t value, std::uint32_t count) noexcept {
    return (value >> count) | (value << (32u - count));
}

inline std::uint32_t choose(std::uint32_t x, std::uint32_t y,
                            std::uint32_t z) noexcept {
    return (x & y) ^ (~x & z);
}

inline std::uint32_t majority(std::uint32_t x, std::uint32_t y,
                              std::uint32_t z) noexcept {
    return (x & y) ^ (x & z) ^ (y & z);
}

inline std::uint32_t big_sigma0(std::uint32_t x) noexcept {
    return rotr(x, 2) ^ rotr(x, 13) ^ rotr(x, 22);
}

inline std::uint32_t big_sigma1(std::uint32_t x) noexcept {
    return rotr(x, 6) ^ rotr(x, 11) ^ rotr(x, 25);
}

inline std::uint32_t small_sigma0(std::uint32_t x) noexcept {
    return rotr(x, 7) ^ rotr(x, 18) ^ (x >> 3);
}

inline std::uint32_t small_sigma1(std::uint32_t x) noexcept {
    return rotr(x, 17) ^ rotr(x, 19) ^ (x >> 10);
}

class Sha256Context {
public:
    Sha256Context() noexcept {
        state_[0] = 0x6a09e667u;
        state_[1] = 0xbb67ae85u;
        state_[2] = 0x3c6ef372u;
        state_[3] = 0xa54ff53au;
        state_[4] = 0x510e527fu;
        state_[5] = 0x9b05688cu;
        state_[6] = 0x1f83d9abu;
        state_[7] = 0x5be0cd19u;
    }

    void update(const std::uint8_t* data, std::size_t size) noexcept {
        total_size_ += size;
        while (size != 0) {
            const std::size_t copied =
                std::min(size, block_.size() - block_size_);
            std::memcpy(block_.data() + block_size_, data, copied);
            block_size_ += copied;
            data += copied;
            size -= copied;
            if (block_size_ == block_.size()) {
                compress(block_.data());
                block_size_ = 0;
            }
        }
    }

    Digest finish() noexcept {
        const std::uint64_t bit_size = total_size_ * 8u;
        block_[block_size_++] = 0x80u;
        if (block_size_ > 56) {
            std::memset(block_.data() + block_size_, 0, 64 - block_size_);
            compress(block_.data());
            block_size_ = 0;
        }
        std::memset(block_.data() + block_size_, 0, 56 - block_size_);
        for (std::size_t i = 0; i < 8; ++i) {
            block_[56 + i] =
                static_cast<std::uint8_t>(bit_size >> (56 - 8 * i));
        }
        compress(block_.data());

        Digest result{};
        for (std::size_t i = 0; i < 8; ++i) {
            result[4 * i] = static_cast<std::uint8_t>(state_[i] >> 24);
            result[4 * i + 1] = static_cast<std::uint8_t>(state_[i] >> 16);
            result[4 * i + 2] = static_cast<std::uint8_t>(state_[i] >> 8);
            result[4 * i + 3] = static_cast<std::uint8_t>(state_[i]);
        }
        return result;
    }

private:
    void compress(const std::uint8_t* block) noexcept {
        std::uint32_t words[64]{};
        for (std::size_t i = 0; i < 16; ++i) {
            words[i] = (static_cast<std::uint32_t>(block[4 * i]) << 24) |
                       (static_cast<std::uint32_t>(block[4 * i + 1]) << 16) |
                       (static_cast<std::uint32_t>(block[4 * i + 2]) << 8) |
                       static_cast<std::uint32_t>(block[4 * i + 3]);
        }
        for (std::size_t i = 16; i < 64; ++i) {
            words[i] = small_sigma1(words[i - 2]) + words[i - 7] +
                       small_sigma0(words[i - 15]) + words[i - 16];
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
            const std::uint32_t temp1 =
                h + big_sigma1(e) + choose(e, f, g) +
                kSha256RoundConstants[i] + words[i];
            const std::uint32_t temp2 = big_sigma0(a) + majority(a, b, c);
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

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> block_{};
    std::size_t block_size_ = 0;
    std::uint64_t total_size_ = 0;
};

}  // namespace

Digest sha256(ByteView data) {
    Sha256Context context;
    context.update(data.data(), data.size());
    return context.finish();
}

Digest hmac_sha256(ByteView key, ByteView data) {
    std::array<std::uint8_t, 64> normalized_key{};
    if (key.size() > normalized_key.size()) {
        const Digest hashed_key = sha256(key);
        std::memcpy(normalized_key.data(), hashed_key.data(), hashed_key.size());
    } else if (!key.empty()) {
        std::memcpy(normalized_key.data(), key.data(), key.size());
    }

    std::array<std::uint8_t, 64> inner_pad{};
    std::array<std::uint8_t, 64> outer_pad{};
    for (std::size_t i = 0; i < normalized_key.size(); ++i) {
        inner_pad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x36u);
        outer_pad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x5Cu);
    }

    Sha256Context inner;
    inner.update(inner_pad.data(), inner_pad.size());
    inner.update(data.data(), data.size());
    const Digest inner_digest = inner.finish();

    Sha256Context outer;
    outer.update(outer_pad.data(), outer_pad.size());
    outer.update(inner_digest.data(), inner_digest.size());
    return outer.finish();
}

CryptoCallbacks default_crypto() {
    return CryptoCallbacks{
        [](ByteView data) { return sha256(data); },
        [](ByteView key, ByteView data) { return hmac_sha256(key, data); }};
}

Mac mac8(const Digest& digest) noexcept {
    Mac result{};
    std::copy(digest.begin(), digest.begin() + result.size(), result.begin());
    return result;
}

std::string bytes_to_hex(ByteView bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (const std::uint8_t byte : bytes) {
        result.push_back(kHex[byte >> 4]);
        result.push_back(kHex[byte & 0x0Fu]);
    }
    return result;
}

}  // namespace zrtp
