// 测试专用的最小 SHA-1 实现 (仅用于构造 RFC 3972 合规夹具与 KAT 校验；
// 生产库本身通过注入回调使用外部哈希，不包含任何密码学代码)。
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "send/send.hpp"

namespace send_test {

class Sha1 {
public:
    Sha1() { reset(); }

    void reset() {
        h_[0] = 0x67452301u;
        h_[1] = 0xEFCDAB89u;
        h_[2] = 0x98BADCFEu;
        h_[3] = 0x10325476u;
        h_[4] = 0xC3D2E1F0u;
        buffer_len_ = 0;
        bit_len_ = 0;
    }

    void update(const std::uint8_t* data, std::size_t len) {
        bit_len_ += static_cast<std::uint64_t>(len) * 8;
        for (std::size_t i = 0; i < len; ++i) {
            buffer_[buffer_len_++] = data[i];
            if (buffer_len_ == 64) {
                processBlock(buffer_);
                buffer_len_ = 0;
            }
        }
    }

    std::array<std::uint8_t, 20> finalize() {
        const std::uint64_t bits = bit_len_;
        buffer_[buffer_len_++] = 0x80;
        if (buffer_len_ > 56) {
            while (buffer_len_ < 64) buffer_[buffer_len_++] = 0;
            processBlock(buffer_);
            buffer_len_ = 0;
        }
        while (buffer_len_ < 56) buffer_[buffer_len_++] = 0;
        for (int i = 7; i >= 0; --i) {
            buffer_[buffer_len_++] = static_cast<std::uint8_t>((bits >> (8 * i)) & 0xFF);
        }
        processBlock(buffer_);

        std::array<std::uint8_t, 20> out{};
        for (int i = 0; i < 5; ++i) {
            out[i * 4 + 0] = static_cast<std::uint8_t>((h_[i] >> 24) & 0xFF);
            out[i * 4 + 1] = static_cast<std::uint8_t>((h_[i] >> 16) & 0xFF);
            out[i * 4 + 2] = static_cast<std::uint8_t>((h_[i] >> 8) & 0xFF);
            out[i * 4 + 3] = static_cast<std::uint8_t>(h_[i] & 0xFF);
        }
        reset();
        return out;
    }

    static std::array<std::uint8_t, 20> digest(send::ByteView v) {
        Sha1 sha;
        sha.update(v.data(), v.size());
        return sha.finalize();
    }

    static std::vector<std::uint8_t> digestVec(send::ByteView v) {
        auto d = digest(v);
        return std::vector<std::uint8_t>(d.begin(), d.end());
    }

private:
    static std::uint32_t rotl(std::uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

    void processBlock(const std::uint8_t* p) {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(p[i * 4]) << 24) |
                   (static_cast<std::uint32_t>(p[i * 4 + 1]) << 16) |
                   (static_cast<std::uint32_t>(p[i * 4 + 2]) << 8) |
                   static_cast<std::uint32_t>(p[i * 4 + 3]);
        }
        for (int i = 16; i < 80; ++i) {
            std::uint32_t x = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16];
            w[i] = rotl(x, 1);
        }

        std::uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4];

        for (int i = 0; i < 20; ++i) {
            std::uint32_t f = (b & c) | ((~b) & d);
            std::uint32_t t = rotl(a, 5) + f + e + w[i] + 0x5A827999u;
            e = d;
            d = c;
            c = rotl(b, 30);
            b = a;
            a = t;
        }
        for (int i = 20; i < 40; ++i) {
            std::uint32_t f = b ^ c ^ d;
            std::uint32_t t = rotl(a, 5) + f + e + w[i] + 0x6ED9EBA1u;
            e = d;
            d = c;
            c = rotl(b, 30);
            b = a;
            a = t;
        }
        for (int i = 40; i < 60; ++i) {
            std::uint32_t f = (b & c) | (b & d) | (c & d);
            std::uint32_t t = rotl(a, 5) + f + e + w[i] + 0x8F1BBCDCu;
            e = d;
            d = c;
            c = rotl(b, 30);
            b = a;
            a = t;
        }
        for (int i = 60; i < 80; ++i) {
            std::uint32_t f = b ^ c ^ d;
            std::uint32_t t = rotl(a, 5) + f + e + w[i] + 0xCA62C1D6u;
            e = d;
            d = c;
            c = rotl(b, 30);
            b = a;
            a = t;
        }

        h_[0] += a;
        h_[1] += b;
        h_[2] += c;
        h_[3] += d;
        h_[4] += e;
    }

    std::uint32_t h_[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    std::uint8_t buffer_[64] = {};
    std::size_t buffer_len_ = 0;
    std::uint64_t bit_len_ = 0;
};

}  // namespace send_test
