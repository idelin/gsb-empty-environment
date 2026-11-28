#include "zfsv/sha256.h"

#include <cstring>

namespace zfsv {

namespace {

constexpr uint32_t kRoundConstants[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU,
    0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U, 0xd807aa98U, 0x12835b01U,
    0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U,
    0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U,
    0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U,
    0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
    0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U,
    0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U, 0x1e376c08U,
    0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU,
    0x682e6ff3U, 0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

inline uint32_t rotr(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32U - n));
}

} // namespace

Sha256::Sha256() {
    h_[0] = 0x6a09e667U;
    h_[1] = 0xbb67ae85U;
    h_[2] = 0x3c6ef372U;
    h_[3] = 0xa54ff53aU;
    h_[4] = 0x510e527fU;
    h_[5] = 0x9b05688cU;
    h_[6] = 0x1f83d9abU;
    h_[7] = 0x5be0cd19U;
}

void Sha256::compress(const uint8_t* block) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        const size_t o = static_cast<size_t>(i) * 4;
        w[i] = (static_cast<uint32_t>(block[o]) << 24) |
               (static_cast<uint32_t>(block[o + 1]) << 16) |
               (static_cast<uint32_t>(block[o + 2]) << 8) |
               static_cast<uint32_t>(block[o + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^
                            (w[i - 15] >> 3);
        const uint32_t s1 =
            rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = h_[0];
    uint32_t b = h_[1];
    uint32_t c = h_[2];
    uint32_t d = h_[3];
    uint32_t e = h_[4];
    uint32_t f = h_[5];
    uint32_t g = h_[6];
    uint32_t h = h_[7];

    for (int i = 0; i < 64; ++i) {
        const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = h + s1 + ch + kRoundConstants[i] + w[i];
        const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    h_[0] += a;
    h_[1] += b;
    h_[2] += c;
    h_[3] += d;
    h_[4] += e;
    h_[5] += f;
    h_[6] += g;
    h_[7] += h;
}

void Sha256::update(const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    total_len_ += len;
    while (len > 0) {
        const size_t space = sizeof(buf_) - buf_len_;
        const size_t take = (len < space) ? len : space;
        std::memcpy(buf_ + buf_len_, p, take);
        buf_len_ += take;
        p += take;
        len -= take;
        if (buf_len_ == sizeof(buf_)) {
            compress(buf_);
            buf_len_ = 0;
        }
    }
}

Sha256::Digest Sha256::final() {
    const uint64_t bit_len = total_len_ * 8U;
    const uint8_t one = 0x80;
    update(&one, 1);
    const uint8_t zero = 0;
    while (buf_len_ != 56) {
        update(&zero, 1);
    }
    uint8_t len_bytes[8];
    for (int i = 0; i < 8; ++i) {
        len_bytes[i] =
            static_cast<uint8_t>((bit_len >> (8 * (7 - i))) & 0xFFU);
    }
    update(len_bytes, sizeof(len_bytes));

    Digest out{};
    for (int i = 0; i < 8; ++i) {
        const uint32_t v = h_[i];
        const size_t o = static_cast<size_t>(i) * 4;
        out[o] = static_cast<uint8_t>((v >> 24) & 0xFFU);
        out[o + 1] = static_cast<uint8_t>((v >> 16) & 0xFFU);
        out[o + 2] = static_cast<uint8_t>((v >> 8) & 0xFFU);
        out[o + 3] = static_cast<uint8_t>(v & 0xFFU);
    }
    return out;
}

Sha256::Digest Sha256::hash(const void* data, size_t len) {
    Sha256 s;
    s.update(data, len);
    return s.final();
}

} // namespace zfsv
