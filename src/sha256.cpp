#include "ptp_security/sha256.hpp"

#include <cstring>

namespace ptpsec {

namespace {

constexpr std::uint32_t kSha256K[64] = {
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
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

inline std::uint32_t rotr32(std::uint32_t value, unsigned int count) {
    return (value >> count) | (value << (32 - count));
}

} // namespace

Sha256::Sha256() {
    state_[0] = 0x6a09e667U;
    state_[1] = 0xbb67ae85U;
    state_[2] = 0x3c6ef372U;
    state_[3] = 0xa54ff53aU;
    state_[4] = 0x510e527fU;
    state_[5] = 0x9b05688cU;
    state_[6] = 0x1f83d9abU;
    state_[7] = 0x5be0cd19U;
}

void Sha256::compress(const std::uint8_t block[64]) {
    std::uint32_t words[64];
    for (int i = 0; i < 16; ++i) {
        words[i] = readBe32(block + i * 4);
    }
    for (int i = 16; i < 64; ++i) {
        const std::uint32_t x15 = words[i - 15];
        const std::uint32_t x2 = words[i - 2];
        const std::uint32_t s0 = rotr32(x15, 7) ^ rotr32(x15, 18) ^ (x15 >> 3);
        const std::uint32_t s1 = rotr32(x2, 17) ^ rotr32(x2, 19) ^ (x2 >> 10);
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
        const std::uint32_t ch = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 = h + s1 + ch + kSha256K[i] + words[i];
        const std::uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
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

void Sha256::update(const std::uint8_t* data, std::size_t length) {
    total_bits_ += static_cast<std::uint64_t>(length) * 8U;

    while (length > 0) {
        const std::size_t available = 64 - buffer_length_;
        const std::size_t copied = length < available ? length : available;
        std::memcpy(buffer_ + buffer_length_, data, copied);
        buffer_length_ += copied;
        data += copied;
        length -= copied;

        if (buffer_length_ == 64) {
            compress(buffer_);
            buffer_length_ = 0;
        }
    }
}

void Sha256::update(const ByteVector& data) {
    update(data.data(), data.size());
}

ByteVector Sha256::finalize() {
    const std::uint64_t total_bits = total_bits_;
    buffer_[buffer_length_++] = 0x80U;

    if (buffer_length_ > 56) {
        while (buffer_length_ < 64) {
            buffer_[buffer_length_++] = 0;
        }
        compress(buffer_);
        buffer_length_ = 0;
    }

    while (buffer_length_ < 56) {
        buffer_[buffer_length_++] = 0;
    }
    writeBe64(buffer_ + 56, total_bits);
    compress(buffer_);

    ByteVector digest(32);
    for (int i = 0; i < 8; ++i) {
        writeBe32(digest.data() + i * 4, state_[i]);
    }
    return digest;
}

ByteVector Sha256::hash(const std::uint8_t* data, std::size_t length) {
    Sha256 hasher;
    hasher.update(data, length);
    return hasher.finalize();
}

ByteVector Sha256::hash(const ByteVector& data) {
    return hash(data.data(), data.size());
}

ByteVector hmacSha256(const ByteVector& key, const std::uint8_t* message,
                      std::size_t message_length) {
    ByteVector normalized_key = key;
    if (normalized_key.size() > 64) {
        normalized_key = Sha256::hash(normalized_key);
    }
    normalized_key.resize(64, 0);

    ByteVector inner_pad(64);
    ByteVector outer_pad(64);
    for (std::size_t i = 0; i < 64; ++i) {
        inner_pad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x36U);
        outer_pad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x5CU);
    }

    Sha256 inner;
    inner.update(inner_pad);
    inner.update(message, message_length);
    const ByteVector inner_digest = inner.finalize();

    Sha256 outer;
    outer.update(outer_pad);
    outer.update(inner_digest);
    return outer.finalize();
}

ByteVector hmacSha256(const ByteVector& key, const ByteVector& message) {
    return hmacSha256(key, message.data(), message.size());
}

ByteVector hmacSha256Truncated128(const ByteVector& key,
                                  const std::uint8_t* message,
                                  std::size_t message_length) {
    ByteVector full = hmacSha256(key, message, message_length);
    full.resize(16);
    return full;
}

ByteVector hmacSha256Truncated128(const ByteVector& key,
                                  const ByteVector& message) {
    return hmacSha256Truncated128(key, message.data(), message.size());
}

} // namespace ptpsec
