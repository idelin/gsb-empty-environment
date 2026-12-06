// Self-contained FIPS 180-4 SHA-256, C++17 standard library only.

#include "rpmscan/rpmscan.hpp"

#include <array>
#include <cstdint>
#include <cstring>

namespace rpmscan {

namespace {

constexpr std::uint32_t kK[64] = {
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
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

inline std::uint32_t rotr(std::uint32_t value, unsigned shift) {
    return (value >> shift) | (value << (32u - shift));
}

class Sha256Hasher {
public:
    Sha256Hasher() {
        state_ = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                  0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    }

    void update(const std::uint8_t* data, std::size_t length) {
        if (data == nullptr || length == 0) {
            return;
        }
        bitLength_ += static_cast<std::uint64_t>(length) * 8u;

        if (bufferLen_ > 0) {
            const std::size_t needed = 64u - bufferLen_;
            const std::size_t take = length < needed ? length : needed;
            std::memcpy(buffer_.data() + bufferLen_, data, take);
            bufferLen_ += take;
            data += take;
            length -= take;
            if (bufferLen_ == 64u) {
                transform(buffer_.data());
                bufferLen_ = 0;
            }
        }

        while (length >= 64u) {
            transform(data);
            data += 64u;
            length -= 64u;
        }

        if (length > 0) {
            std::memcpy(buffer_.data(), data, length);
            bufferLen_ = length;
        }
    }

    std::string finalHex() {
        const std::uint64_t bitLength = bitLength_;
        std::uint8_t pad = 0x80u;
        update(&pad, 1);

        const std::uint8_t zero = 0;
        while (bufferLen_ != 56u) {
            update(&zero, 1);
        }

        std::uint8_t lengthBytes[8];
        for (int i = 0; i < 8; ++i) {
            lengthBytes[i] =
                static_cast<std::uint8_t>((bitLength >> (56 - 8 * i)) & 0xffu);
        }
        update(lengthBytes, sizeof(lengthBytes));

        static const char kHex[] = "0123456789abcdef";
        std::string digest;
        digest.resize(64);
        for (std::size_t i = 0; i < 8; ++i) {
            const std::uint32_t word = state_[i];
            for (int byte = 0; byte < 4; ++byte) {
                const auto value = static_cast<std::uint8_t>(
                    (word >> (24 - 8 * byte)) & 0xffu);
                digest[(i * 4u + static_cast<std::size_t>(byte)) * 2u] =
                    kHex[value >> 4];
                digest[(i * 4u + static_cast<std::size_t>(byte)) * 2u + 1u] =
                    kHex[value & 0x0fu];
            }
        }
        return digest;
    }

private:
    void transform(const std::uint8_t* block) {
        std::array<std::uint32_t, 64> w{};
        for (std::size_t i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(block[i * 4u]) << 24) |
                   (static_cast<std::uint32_t>(block[i * 4u + 1u]) << 16) |
                   (static_cast<std::uint32_t>(block[i * 4u + 2u]) << 8) |
                   static_cast<std::uint32_t>(block[i * 4u + 3u]);
        }
        for (std::size_t i = 16; i < 64; ++i) {
            const std::uint32_t x0 = w[i - 15];
            const std::uint32_t x1 = w[i - 2];
            const std::uint32_t sigma0 =
                rotr(x0, 7) ^ rotr(x0, 18) ^ (x0 >> 3);
            const std::uint32_t sigma1 =
                rotr(x1, 17) ^ rotr(x1, 19) ^ (x1 >> 10);
            w[i] = w[i - 16] + sigma0 + w[i - 7] + sigma1;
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
            const std::uint32_t s1 =
                rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ (~e & g);
            const std::uint32_t temp1 = h + s1 + ch + kK[i] + w[i];
            const std::uint32_t s0 =
                rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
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

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t bufferLen_ = 0;
    std::uint64_t bitLength_ = 0;
};

}  // namespace

std::string sha256Hex(const std::uint8_t* data, std::size_t size) {
    Sha256Hasher hasher;
    hasher.update(data, size);
    return hasher.finalHex();
}

std::string sha256Hex(const std::vector<std::uint8_t>& data) {
    return sha256Hex(data.empty() ? nullptr : data.data(), data.size());
}

}  // namespace rpmscan
