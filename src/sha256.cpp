#include "tcg_opal/sha256.hpp"

#include <cstring>

namespace tcg::opal {

namespace {

constexpr std::uint32_t kRoundConstants[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

std::uint32_t rotr32(std::uint32_t value, unsigned shift) {
    return (value >> shift) | (value << (32u - shift));
}

class Sha256Context {
public:
    Sha256Context() {
        state_[0] = 0x6a09e667u;
        state_[1] = 0xbb67ae85u;
        state_[2] = 0x3c6ef372u;
        state_[3] = 0xa54ff53au;
        state_[4] = 0x510e527fu;
        state_[5] = 0x9b05688cu;
        state_[6] = 0x1f83d9abu;
        state_[7] = 0x5be0cd19u;
    }

    void update(const Byte* data, std::size_t length) {
        for (std::size_t i = 0; i < length; ++i) {
            buffer_[bufferLength_++] = data[i];
            if (bufferLength_ == 64) {
                compress(buffer_);
                bufferLength_ = 0;
                totalLength_ += 64;
            }
        }
    }

    Sha256Digest finalize() {
        const std::uint64_t bitLength = (totalLength_ + bufferLength_) * 8ULL;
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
            buffer_[bufferLength_++] = static_cast<Byte>((bitLength >> (8 * i)) & 0xFFu);
        }
        compress(buffer_);

        Sha256Digest digest{};
        for (std::size_t i = 0; i < 8; ++i) {
            digest[i * 4 + 0] = static_cast<Byte>((state_[i] >> 24) & 0xFFu);
            digest[i * 4 + 1] = static_cast<Byte>((state_[i] >> 16) & 0xFFu);
            digest[i * 4 + 2] = static_cast<Byte>((state_[i] >> 8) & 0xFFu);
            digest[i * 4 + 3] = static_cast<Byte>(state_[i] & 0xFFu);
        }
        return digest;
    }

private:
    void compress(const Byte* block) {
        std::uint32_t words[64];
        for (int i = 0; i < 16; ++i) {
            words[i] = beLoad32(block + i * 4);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t x = words[i - 15];
            const std::uint32_t y = words[i - 2];
            const std::uint32_t s0 = rotr32(x, 7) ^ rotr32(x, 18) ^ (x >> 3);
            const std::uint32_t s1 = rotr32(y, 17) ^ rotr32(y, 19) ^ (y >> 10);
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

        for (int i = 0; i < 64; ++i) {
            const std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            const std::uint32_t choice = (e & f) ^ (~e & g);
            const std::uint32_t temp1 = h + s1 + choice + kRoundConstants[i] + words[i];
            const std::uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = s0 + majority;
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

    std::uint32_t state_[8]{};
    Byte buffer_[64]{};
    std::size_t bufferLength_ = 0;
    std::uint64_t totalLength_ = 0;
};

} // namespace

Sha256Digest sha256(ByteView input) {
    Sha256Context context;
    if (input.size() != 0) {
        context.update(input.data(), input.size());
    }
    return context.finalize();
}

Sha256Digest sha256(const std::vector<Byte>& input) {
    return sha256(ByteView(input));
}

Sha256Digest sha256String(const std::string& input) {
    return sha256(ByteView(reinterpret_cast<const Byte*>(input.data()), input.size()));
}

bool constantTimeEqual(ByteView left, ByteView right) {
    if (left.size() != right.size()) {
        return false;
    }
    Byte difference = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        difference = static_cast<Byte>(difference ^ (left[i] ^ right[i]));
    }
    return difference == 0;
}

bool constantTimeEqual(const Sha256Digest& left, const Sha256Digest& right) {
    return constantTimeEqual(ByteView(left), ByteView(right));
}

std::string toHex(const Sha256Digest& digest) {
    static const char kHex[] = "0123456789abcdef";
    std::string result;
    result.resize(digest.size() * 2);
    for (std::size_t i = 0; i < digest.size(); ++i) {
        result[i * 2] = kHex[digest[i] >> 4];
        result[i * 2 + 1] = kHex[digest[i] & 0x0F];
    }
    return result;
}

} // namespace tcg::opal
