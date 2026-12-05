#include "gsb/crypto.hpp"

#include <cstring>
#include <iomanip>
#include <sstream>

namespace gsb {

namespace {

constexpr uint32_t kSha256K[64] = {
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

uint32_t rotr32(uint32_t value, uint32_t bits) {
    return (value >> bits) | (value << (32 - bits));
}

} // namespace

void Sha256::transform(const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<uint32_t>(block[4 * i]) << 24) |
               (static_cast<uint32_t>(block[4 * i + 1]) << 16) |
               (static_cast<uint32_t>(block[4 * i + 2]) << 8) |
               static_cast<uint32_t>(block[4 * i + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t sigma0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^
                          (w[i - 15] >> 3);
        uint32_t sigma1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^
                          (w[i - 2] >> 10);
        w[i] = w[i - 16] + sigma0 + w[i - 7] + sigma1;
    }

    uint32_t a = state_[0];
    uint32_t b = state_[1];
    uint32_t c = state_[2];
    uint32_t d = state_[3];
    uint32_t e = state_[4];
    uint32_t f = state_[5];
    uint32_t g = state_[6];
    uint32_t h = state_[7];

    for (int i = 0; i < 64; ++i) {
        uint32_t big_sigma1 =
            rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t choice = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + big_sigma1 + choice + kSha256K[i] + w[i];

        uint32_t big_sigma0 =
            rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = big_sigma0 + majority;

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

void Sha256::update(const uint8_t* data, std::size_t length) {
    if (data == nullptr) return;
    for (std::size_t i = 0; i < length; ++i) {
        buffer_[buffer_length_++] = data[i];
        ++total_length_;
        if (buffer_length_ == 64) {
            transform(buffer_);
            buffer_length_ = 0;
        }
    }
}

std::array<uint8_t, 32> Sha256::finalize() {
    const uint64_t bit_length = total_length_ * 8;

    buffer_[buffer_length_++] = 0x80;
    if (buffer_length_ > 56) {
        while (buffer_length_ < 64) {
            buffer_[buffer_length_++] = 0x00;
        }
        transform(buffer_);
        buffer_length_ = 0;
    }
    while (buffer_length_ < 56) {
        buffer_[buffer_length_++] = 0x00;
    }
    for (int shift = 56; shift >= 0; shift -= 8) {
        buffer_[buffer_length_++] =
            static_cast<uint8_t>((bit_length >> shift) & 0xFFu);
    }
    transform(buffer_);

    std::array<uint8_t, 32> digest{};
    for (int i = 0; i < 8; ++i) {
        digest[4 * i + 0] = static_cast<uint8_t>((state_[i] >> 24) & 0xFFu);
        digest[4 * i + 1] = static_cast<uint8_t>((state_[i] >> 16) & 0xFFu);
        digest[4 * i + 2] = static_cast<uint8_t>((state_[i] >> 8) & 0xFFu);
        digest[4 * i + 3] = static_cast<uint8_t>(state_[i] & 0xFFu);
    }
    return digest;
}

std::array<uint8_t, 32> sha256(const uint8_t* data, std::size_t length) {
    Sha256 hasher;
    hasher.update(data, length);
    return hasher.finalize();
}

std::array<uint8_t, 32> sha256(const std::vector<uint8_t>& data) {
    return sha256(data.data(), data.size());
}

std::array<uint8_t, 32> sha256(const std::string& data) {
    return sha256(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

std::array<uint8_t, 32> hmacSha256(const uint8_t* key,
                                   std::size_t key_length,
                                   const uint8_t* message,
                                   std::size_t message_length) {
    std::array<uint8_t, 64> normalized_key{};
    if (key_length > 64) {
        std::array<uint8_t, 32> hashed = sha256(key, key_length);
        std::memcpy(normalized_key.data(), hashed.data(), hashed.size());
    } else if (key_length > 0 && key != nullptr) {
        std::memcpy(normalized_key.data(), key, key_length);
    }

    std::array<uint8_t, 64> ipad{};
    std::array<uint8_t, 64> opad{};
    for (std::size_t i = 0; i < 64; ++i) {
        ipad[i] = normalized_key[i] ^ 0x36;
        opad[i] = normalized_key[i] ^ 0x5c;
    }

    Sha256 inner;
    inner.update(ipad.data(), ipad.size());
    inner.update(message, message_length);
    std::array<uint8_t, 32> inner_digest = inner.finalize();

    Sha256 outer;
    outer.update(opad.data(), opad.size());
    outer.update(inner_digest.data(), inner_digest.size());
    return outer.finalize();
}

std::array<uint8_t, 32> hmacSha256(const std::vector<uint8_t>& key,
                                    const std::vector<uint8_t>& message) {
    return hmacSha256(key.data(), key.size(), message.data(), message.size());
}

bool constantTimeEquals(const uint8_t* left, const uint8_t* right,
                        std::size_t length) {
    if (left == nullptr || right == nullptr) return false;
    uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference = static_cast<uint8_t>(difference ^ (left[i] ^ right[i]));
    }
    return difference == 0;
}

std::string toHex(const uint8_t* data, std::size_t length) {
    std::ostringstream stream;
    stream << std::hex << std::setfill('0');
    for (std::size_t i = 0; i < length; ++i) {
        stream << std::setw(2) << static_cast<unsigned>(data[i]);
    }
    return stream.str();
}

std::string toHex(const std::array<uint8_t, 32>& digest) {
    return toHex(digest.data(), digest.size());
}

} // namespace gsb
