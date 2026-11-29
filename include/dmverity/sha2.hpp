// dmverity::sha256 / dmverity::sha512
//
// Zero-dependency, FIPS 180-4 compliant implementations of the SHA-256 and
// SHA-512 message digest algorithms.  Header-only and allocation free.

#ifndef DMVERITY_SHA2_HPP
#define DMVERITY_SHA2_HPP

#include <array>
#include <cstddef>
#include <cstdint>

namespace dmverity {

namespace detail {

inline uint32_t rotr32(uint32_t value, unsigned amount) noexcept {
    return (value >> amount) | (value << (32u - amount));
}

inline uint64_t rotr64(uint64_t value, unsigned amount) noexcept {
    return (value >> amount) | (value << (64u - amount));
}

inline uint32_t load_be32(const uint8_t* bytes) noexcept {
    return (uint32_t(bytes[0]) << 24) | (uint32_t(bytes[1]) << 16) |
           (uint32_t(bytes[2]) << 8) | uint32_t(bytes[3]);
}

inline uint64_t load_be64(const uint8_t* bytes) noexcept {
    return (uint64_t(bytes[0]) << 56) | (uint64_t(bytes[1]) << 48) |
           (uint64_t(bytes[2]) << 40) | (uint64_t(bytes[3]) << 32) |
           (uint64_t(bytes[4]) << 24) | (uint64_t(bytes[5]) << 16) |
           (uint64_t(bytes[6]) << 8) | uint64_t(bytes[7]);
}

inline void store_be32(uint8_t* out, uint32_t value) noexcept {
    out[0] = uint8_t(value >> 24);
    out[1] = uint8_t(value >> 16);
    out[2] = uint8_t(value >> 8);
    out[3] = uint8_t(value);
}

inline void store_be64(uint8_t* out, uint64_t value) noexcept {
    out[0] = uint8_t(value >> 56);
    out[1] = uint8_t(value >> 48);
    out[2] = uint8_t(value >> 40);
    out[3] = uint8_t(value >> 32);
    out[4] = uint8_t(value >> 24);
    out[5] = uint8_t(value >> 16);
    out[6] = uint8_t(value >> 8);
    out[7] = uint8_t(value);
}

}  // namespace detail

// Streaming SHA-256 (FIPS 180-4 Section 6.2).
class Sha256 {
public:
    static constexpr size_t DIGEST_SIZE = 32;
    static constexpr size_t BLOCK_SIZE = 64;

    Sha256() noexcept { reset(); }

    void reset() noexcept {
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

    void update(const uint8_t* data, size_t length) noexcept {
        bit_length_ += uint64_t(length) * 8u;
        while (length != 0) {
            size_t copied = BLOCK_SIZE - buffer_length_;
            if (copied > length) {
                copied = length;
            }
            for (size_t i = 0; i < copied; ++i) {
                buffer_[buffer_length_ + i] = data[i];
            }
            buffer_length_ += copied;
            data += copied;
            length -= copied;
            if (buffer_length_ == BLOCK_SIZE) {
                compress(buffer_);
                buffer_length_ = 0;
            }
        }
    }

    void finish(uint8_t* digest) noexcept {
        uint64_t bit_length = bit_length_;
        buffer_[buffer_length_] = 0x80u;
        ++buffer_length_;
        if (buffer_length_ > 56u) {
            while (buffer_length_ < BLOCK_SIZE) {
                buffer_[buffer_length_] = 0u;
                ++buffer_length_;
            }
            compress(buffer_);
            buffer_length_ = 0;
        }
        while (buffer_length_ < 56u) {
            buffer_[buffer_length_] = 0u;
            ++buffer_length_;
        }
        detail::store_be64(buffer_ + 56, bit_length);
        compress(buffer_);
        for (size_t i = 0; i < 8; ++i) {
            detail::store_be32(digest + (i * 4u), state_[i]);
        }
    }

private:
    void compress(const uint8_t* block) noexcept {
        static const uint32_t k[64] = {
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

        uint32_t w[64];
        for (size_t i = 0; i < 16; ++i) {
            w[i] = detail::load_be32(block + (i * 4u));
        }
        for (size_t i = 16; i < 64; ++i) {
            uint32_t small_s0 = detail::rotr32(w[i - 15u], 7) ^
                                detail::rotr32(w[i - 15u], 18) ^
                                (w[i - 15u] >> 3);
            uint32_t small_s1 = detail::rotr32(w[i - 2u], 17) ^
                                detail::rotr32(w[i - 2u], 19) ^
                                (w[i - 2u] >> 10);
            w[i] = w[i - 16u] + small_s0 + w[i - 7u] + small_s1;
        }

        uint32_t a = state_[0];
        uint32_t b = state_[1];
        uint32_t c = state_[2];
        uint32_t d = state_[3];
        uint32_t e = state_[4];
        uint32_t f = state_[5];
        uint32_t g = state_[6];
        uint32_t h = state_[7];

        for (size_t i = 0; i < 64; ++i) {
            uint32_t big_s1 = detail::rotr32(e, 6) ^ detail::rotr32(e, 11) ^
                              detail::rotr32(e, 25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t temp1 = h + big_s1 + ch + k[i] + w[i];
            uint32_t big_s0 = detail::rotr32(a, 2) ^ detail::rotr32(a, 13) ^
                              detail::rotr32(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = big_s0 + maj;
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

    uint32_t state_[8];
    uint8_t buffer_[BLOCK_SIZE];
    uint64_t bit_length_;
    size_t buffer_length_;
};

// Streaming SHA-512 (FIPS 180-4 Section 6.4).
class Sha512 {
public:
    static constexpr size_t DIGEST_SIZE = 64;
    static constexpr size_t BLOCK_SIZE = 128;

    Sha512() noexcept { reset(); }

    void reset() noexcept {
        state_[0] = 0x6a09e667f3bcc908ull;
        state_[1] = 0xbb67ae8584caa73bull;
        state_[2] = 0x3c6ef372fe94f82bull;
        state_[3] = 0xa54ff53a5f1d36f1ull;
        state_[4] = 0x510e527fade682d1ull;
        state_[5] = 0x9b05688c2b3e6c1full;
        state_[6] = 0x1f83d9abfb41bd6bull;
        state_[7] = 0x5be0cd19137e2179ull;
        bit_length_low_ = 0;
        bit_length_high_ = 0;
        buffer_length_ = 0;
    }

    void update(const uint8_t* data, size_t length) noexcept {
        uint64_t add_bits = uint64_t(length) * 8ull;
        uint64_t old_low = bit_length_low_;
        bit_length_low_ += add_bits;
        if (bit_length_low_ < old_low) {
            ++bit_length_high_;
        }
        bit_length_high_ += uint64_t(length) >> 61;

        while (length != 0) {
            size_t copied = BLOCK_SIZE - buffer_length_;
            if (copied > length) {
                copied = length;
            }
            for (size_t i = 0; i < copied; ++i) {
                buffer_[buffer_length_ + i] = data[i];
            }
            buffer_length_ += copied;
            data += copied;
            length -= copied;
            if (buffer_length_ == BLOCK_SIZE) {
                compress(buffer_);
                buffer_length_ = 0;
            }
        }
    }

    void finish(uint8_t* digest) noexcept {
        uint64_t bit_length_low = bit_length_low_;
        uint64_t bit_length_high = bit_length_high_;
        buffer_[buffer_length_] = 0x80u;
        ++buffer_length_;
        if (buffer_length_ > 112u) {
            while (buffer_length_ < BLOCK_SIZE) {
                buffer_[buffer_length_] = 0u;
                ++buffer_length_;
            }
            compress(buffer_);
            buffer_length_ = 0;
        }
        while (buffer_length_ < 112u) {
            buffer_[buffer_length_] = 0u;
            ++buffer_length_;
        }
        detail::store_be64(buffer_ + 112, bit_length_high);
        detail::store_be64(buffer_ + 120, bit_length_low);
        compress(buffer_);
        for (size_t i = 0; i < 8; ++i) {
            detail::store_be64(digest + (i * 8u), state_[i]);
        }
    }

private:
    void compress(const uint8_t* block) noexcept {
        static const uint64_t k[80] = {
            0x428a2f98d728ae22ull, 0x7137449123ef65cdull,
            0xb5c0fbcfec4d3b2full, 0xe9b5dba58189dbbcull,
            0x3956c25bf348b538ull, 0x59f111f1b605d019ull,
            0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull,
            0xd807aa98a3030242ull, 0x12835b0145706fbeull,
            0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull,
            0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull,
            0x9bdc06a725c71235ull, 0xc19bf174cf692694ull,
            0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull,
            0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull,
            0x2de92c6f592b0275ull, 0x4a7484aa6ea6e483ull,
            0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull,
            0x983e5152ee66dfabull, 0xa831c66d2db43210ull,
            0xb00327c898fb213full, 0xbf597fc7beef0ee4ull,
            0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull,
            0x06ca6351e003826full, 0x142929670a0e6e70ull,
            0x27b70a8546d22ffcull, 0x2e1b21385c26c926ull,
            0x4d2c6dfc5ac42aedull, 0x53380d139d95b3dfull,
            0x650a73548baf63deull, 0x766a0abb3c77b2a8ull,
            0x81c2c92e47edaee6ull, 0x92722c851482353bull,
            0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull,
            0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull,
            0xd192e819d6ef5218ull, 0xd69906245565a910ull,
            0xf40e35855771202aull, 0x106aa07032bbd1b8ull,
            0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull,
            0x2748774cdf8eeb99ull, 0x34b0bcb5e19b48a8ull,
            0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull,
            0x5b9cca4f7763e373ull, 0x682e6ff3d6b2b8a3ull,
            0x748f82ee5defb2fcull, 0x78a5636f43172f60ull,
            0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
            0x90befffa23631e28ull, 0xa4506cebde82bde9ull,
            0xbef9a3f7b2c67915ull, 0xc67178f2e372532bull,
            0xca273eceea26619cull, 0xd186b8c721c0c207ull,
            0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull,
            0x06f067aa72176fbaull, 0x0a637dc5a2c898a6ull,
            0x113f9804bef90daeull, 0x1b710b35131c471bull,
            0x28db77f523047d84ull, 0x32caab7b40c72493ull,
            0x3c9ebe0a15c9bebcull, 0x431d67c49c100d4cull,
            0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull,
            0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull};

        uint64_t w[80];
        for (size_t i = 0; i < 16; ++i) {
            w[i] = detail::load_be64(block + (i * 8u));
        }
        for (size_t i = 16; i < 80; ++i) {
            uint64_t small_s0 = detail::rotr64(w[i - 15u], 1) ^
                                detail::rotr64(w[i - 15u], 8) ^
                                (w[i - 15u] >> 7);
            uint64_t small_s1 = detail::rotr64(w[i - 2u], 19) ^
                                detail::rotr64(w[i - 2u], 61) ^
                                (w[i - 2u] >> 6);
            w[i] = w[i - 16u] + small_s0 + w[i - 7u] + small_s1;
        }

        uint64_t a = state_[0];
        uint64_t b = state_[1];
        uint64_t c = state_[2];
        uint64_t d = state_[3];
        uint64_t e = state_[4];
        uint64_t f = state_[5];
        uint64_t g = state_[6];
        uint64_t h = state_[7];

        for (size_t i = 0; i < 80; ++i) {
            uint64_t big_s1 = detail::rotr64(e, 14) ^ detail::rotr64(e, 18) ^
                              detail::rotr64(e, 41);
            uint64_t ch = (e & f) ^ (~e & g);
            uint64_t temp1 = h + big_s1 + ch + k[i] + w[i];
            uint64_t big_s0 = detail::rotr64(a, 28) ^ detail::rotr64(a, 34) ^
                              detail::rotr64(a, 39);
            uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint64_t temp2 = big_s0 + maj;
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

    uint64_t state_[8];
    uint8_t buffer_[BLOCK_SIZE];
    uint64_t bit_length_low_;
    uint64_t bit_length_high_;
    size_t buffer_length_;
};

// One-shot SHA-256 digest of an arbitrary byte sequence.
inline std::array<uint8_t, Sha256::DIGEST_SIZE>
sha256(const uint8_t* data, size_t length) noexcept {
    std::array<uint8_t, Sha256::DIGEST_SIZE> digest{};
    Sha256 hasher;
    hasher.update(data, length);
    hasher.finish(digest.data());
    return digest;
}

// One-shot SHA-512 digest of an arbitrary byte sequence.
inline std::array<uint8_t, Sha512::DIGEST_SIZE>
sha512(const uint8_t* data, size_t length) noexcept {
    std::array<uint8_t, Sha512::DIGEST_SIZE> digest{};
    Sha512 hasher;
    hasher.update(data, length);
    hasher.finish(digest.data());
    return digest;
}

}  // namespace dmverity

#endif  // DMVERITY_SHA2_HPP
