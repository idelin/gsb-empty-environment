#include "dotnet_audit/dotnet_audit.hpp"

#include <cstring>

namespace dotnet_audit {
namespace {

constexpr uint32_t kK[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu,
    0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u,
    0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u,
    0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u,
    0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u,
    0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u, 0x1e376c08u,
    0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu,
    0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

inline uint32_t rotr(uint32_t value, uint32_t bits) {
    return (value >> bits) | (value << (32u - bits));
}

class Sha256Engine {
public:
    Sha256Engine() : state_{0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u,
                            0xa54ff53au, 0x510e527fu, 0x9b05688cu,
                            0x1f83d9abu, 0x5be0cd19u},
                      buffered_(0), total_len_(0) {}

    void update(const uint8_t* data, std::size_t size) {
        total_len_ += static_cast<uint64_t>(size);
        if (buffered_ != 0) {
            const std::size_t space = 64u - buffered_;
            const std::size_t copied = size < space ? size : space;
            std::memcpy(buffer_ + buffered_, data, copied);
            buffered_ += copied;
            data += copied;
            size -= copied;
            if (buffered_ == 64u) {
                process_block(buffer_);
                buffered_ = 0;
            }
        }
        while (size >= 64u) {
            process_block(data);
            data += 64;
            size -= 64;
        }
        if (size > 0) {
            std::memcpy(buffer_, data, size);
            buffered_ = size;
        }
    }

    Sha256Digest finish() {
        const uint64_t bit_len = total_len_ * 8u;
        buffer_[buffered_++] = 0x80u;
        if (buffered_ > 56u) {
            while (buffered_ < 64u) {
                buffer_[buffered_++] = 0u;
            }
            process_block(buffer_);
            buffered_ = 0;
        }
        while (buffered_ < 56u) {
            buffer_[buffered_++] = 0u;
        }
        for (int i = 7; i >= 0; --i) {
            buffer_[buffered_++] =
                static_cast<uint8_t>((bit_len >> static_cast<uint32_t>(i * 8)) & 0xFFu);
        }
        process_block(buffer_);

        Sha256Digest digest{};
        for (std::size_t i = 0; i < state_.size(); ++i) {
            digest[i * 4u] = static_cast<uint8_t>((state_[i] >> 24) & 0xFFu);
            digest[i * 4u + 1u] =
                static_cast<uint8_t>((state_[i] >> 16) & 0xFFu);
            digest[i * 4u + 2u] =
                static_cast<uint8_t>((state_[i] >> 8) & 0xFFu);
            digest[i * 4u + 3u] =
                static_cast<uint8_t>(state_[i] & 0xFFu);
        }
        return digest;
    }

private:
    void process_block(const uint8_t* block) {
        uint32_t words[64];
        for (std::size_t i = 0; i < 16u; ++i) {
            words[i] = (static_cast<uint32_t>(block[i * 4u]) << 24) |
                       (static_cast<uint32_t>(block[i * 4u + 1u]) << 16) |
                       (static_cast<uint32_t>(block[i * 4u + 2u]) << 8) |
                       static_cast<uint32_t>(block[i * 4u + 3u]);
        }
        for (std::size_t i = 16u; i < 64u; ++i) {
            const uint32_t s0 = rotr(words[i - 15u], 7) ^
                                rotr(words[i - 15u], 18) ^
                                (words[i - 15u] >> 3);
            const uint32_t s1 = rotr(words[i - 2u], 17) ^
                                rotr(words[i - 2u], 19) ^
                                (words[i - 2u] >> 10);
            words[i] = words[i - 16u] + s0 + words[i - 7u] + s1;
        }

        uint32_t a = state_[0];
        uint32_t b = state_[1];
        uint32_t c = state_[2];
        uint32_t d = state_[3];
        uint32_t e = state_[4];
        uint32_t f = state_[5];
        uint32_t g = state_[6];
        uint32_t h = state_[7];

        for (std::size_t i = 0; i < 64u; ++i) {
            const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = h + s1 + ch + kK[i] + words[i];
            const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = s0 + maj;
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

    std::array<uint32_t, 8> state_;
    uint8_t buffer_[64];
    std::size_t buffered_;
    uint64_t total_len_;
};

}  // namespace

Sha256Digest sha256(const uint8_t* data, std::size_t size) {
    Sha256Engine engine;
    engine.update(data, size);
    return engine.finish();
}

Sha256Digest sha256(const std::vector<uint8_t>& data) {
    return sha256(data.data(), data.size());
}

}  // namespace dotnet_audit
