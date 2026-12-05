#include "tesla/sha256.hpp"

#include <cstring>

namespace tesla {

namespace {

constexpr uint32_t kRoundConstants[64] = {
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
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

inline uint32_t rotr32(uint32_t value, uint32_t bits) noexcept {
    return (value >> bits) | (value << (32u - bits));
}

inline uint32_t loadBe32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline void storeBe32(uint8_t* p, uint32_t value) noexcept {
    p[0] = static_cast<uint8_t>((value >> 24) & 0xffu);
    p[1] = static_cast<uint8_t>((value >> 16) & 0xffu);
    p[2] = static_cast<uint8_t>((value >> 8) & 0xffu);
    p[3] = static_cast<uint8_t>(value & 0xffu);
}

} // namespace

Sha256::Sha256() noexcept {
    reset();
}

void Sha256::reset() noexcept {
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

void Sha256::compress(const uint8_t* block) noexcept {
    uint32_t words[64];
    for (uint32_t i = 0; i < 16; ++i) {
        words[i] = loadBe32(block + i * 4);
    }
    for (uint32_t i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr32(words[i - 15], 7) ^
                            rotr32(words[i - 15], 18) ^
                            (words[i - 15] >> 3);
        const uint32_t s1 = rotr32(words[i - 2], 17) ^
                            rotr32(words[i - 2], 19) ^
                            (words[i - 2] >> 10);
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
    }

    uint32_t a = state_[0];
    uint32_t b = state_[1];
    uint32_t c = state_[2];
    uint32_t d = state_[3];
    uint32_t e = state_[4];
    uint32_t f = state_[5];
    uint32_t g = state_[6];
    uint32_t h = state_[7];

    for (uint32_t i = 0; i < 64; ++i) {
        const uint32_t sum1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        const uint32_t choose = (e & f) ^ (~e & g);
        const uint32_t temp1 = h + sum1 + choose + kRoundConstants[i] + words[i];
        const uint32_t sum0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2 = sum0 + majority;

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

void Sha256::update(const uint8_t* data, size_t len) noexcept {
    if (len == 0 || data == nullptr) {
        return;
    }
    bit_length_ += static_cast<uint64_t>(len) * 8u;

    if (buffer_length_ > 0) {
        size_t needed = SHA256_BLOCK_SIZE - buffer_length_;
        size_t copied = len < needed ? len : needed;
        std::memcpy(buffer_ + buffer_length_, data, copied);
        buffer_length_ += copied;
        data += copied;
        len -= copied;
        if (buffer_length_ == SHA256_BLOCK_SIZE) {
            compress(buffer_);
            buffer_length_ = 0;
        }
    }

    while (len >= SHA256_BLOCK_SIZE) {
        compress(data);
        data += SHA256_BLOCK_SIZE;
        len -= SHA256_BLOCK_SIZE;
    }

    if (len > 0) {
        std::memcpy(buffer_, data, len);
        buffer_length_ = len;
    }
}

Sha256Digest Sha256::finalize() noexcept {
    const uint64_t total_bits = bit_length_;

    const uint8_t padding_bit = 0x80u;
    update(&padding_bit, 1);

    const uint8_t zero = 0x00u;
    while (buffer_length_ != 56) {
        update(&zero, 1);
    }

    uint8_t length_bytes[8];
    for (uint32_t i = 0; i < 8; ++i) {
        length_bytes[i] = static_cast<uint8_t>(
            (total_bits >> (56 - i * 8)) & 0xffu);
    }
    update(length_bytes, sizeof(length_bytes));

    Sha256Digest digest{};
    for (uint32_t i = 0; i < 8; ++i) {
        storeBe32(digest.data() + i * 4, state_[i]);
    }

    reset();
    return digest;
}

Sha256Digest Sha256::hash(const uint8_t* data, size_t len) noexcept {
    Sha256 hasher;
    hasher.update(data, len);
    return hasher.finalize();
}

Sha256Digest sha256(const uint8_t* data, size_t len) noexcept {
    return Sha256::hash(data, len);
}

Sha256Digest sha256(const ByteVector& data) noexcept {
    return Sha256::hash(data.data(), data.size());
}

Sha256Digest hmacSha256(const uint8_t* key, size_t key_len,
                        const uint8_t* message, size_t message_len) noexcept {
    uint8_t normalized_key[SHA256_BLOCK_SIZE] = {0};
    if (key_len > SHA256_BLOCK_SIZE) {
        Sha256Digest key_digest = Sha256::hash(key, key_len);
        std::memcpy(normalized_key, key_digest.data(), SHA256_DIGEST_SIZE);
    } else if (key_len > 0 && key != nullptr) {
        std::memcpy(normalized_key, key, key_len);
    }

    uint8_t ipad[SHA256_BLOCK_SIZE];
    uint8_t opad[SHA256_BLOCK_SIZE];
    for (size_t i = 0; i < SHA256_BLOCK_SIZE; ++i) {
        ipad[i] = static_cast<uint8_t>(normalized_key[i] ^ 0x36u);
        opad[i] = static_cast<uint8_t>(normalized_key[i] ^ 0x5cu);
    }

    Sha256 inner;
    inner.update(ipad, sizeof(ipad));
    inner.update(message, message_len);
    Sha256Digest inner_digest = inner.finalize();

    Sha256 outer;
    outer.update(opad, sizeof(opad));
    outer.update(inner_digest.data(), inner_digest.size());
    return outer.finalize();
}

Sha256Digest hmacSha256(const ByteVector& key, const ByteVector& message) noexcept {
    return hmacSha256(key.data(), key.size(), message.data(), message.size());
}

Sha256Digest hmacSha256(const Sha256Digest& key,
                        const uint8_t* message, size_t message_len) noexcept {
    return hmacSha256(key.data(), key.size(), message, message_len);
}

Sha256Digest hmacSha256(const Sha256Digest& key,
                         const ByteVector& message) noexcept {
    return hmacSha256(key.data(), key.size(), message.data(), message.size());
}

ByteVector truncatedHmacSha256(const Sha256Digest& key,
                                const uint8_t* message, size_t message_len,
                                size_t mac_len) {
    Sha256Digest full = hmacSha256(key, message, message_len);
    if (mac_len == 0 || mac_len > SHA256_DIGEST_SIZE) {
        return {};
    }
    return ByteVector(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(mac_len));
}

ByteVector truncatedHmacSha256(const Sha256Digest& key,
                                const ByteVector& message, size_t mac_len) {
    return truncatedHmacSha256(key, message.data(), message.size(), mac_len);
}

bool constantTimeEquals(const uint8_t* a, const uint8_t* b, size_t n) noexcept {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    uint8_t difference = 0;
    for (size_t i = 0; i < n; ++i) {
        difference = static_cast<uint8_t>(difference ^ a[i] ^ b[i]);
    }
    return difference == 0;
}

bool constantTimeEquals(const ByteVector& a, const ByteVector& b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    return constantTimeEquals(a.data(), b.data(), a.size());
}

std::string hexEncode(const uint8_t* data, size_t len) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.resize(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out[i * 2] = digits[(data[i] >> 4) & 0x0fu];
        out[i * 2 + 1] = digits[data[i] & 0x0fu];
    }
    return out;
}

std::string hexEncode(const ByteVector& data) {
    return hexEncode(data.data(), data.size());
}

std::string hexEncode(const Sha256Digest& digest) {
    return hexEncode(digest.data(), digest.size());
}

ByteVector hexDecode(const std::string& hex) {
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    ByteVector out;
    if (hex.size() % 2 != 0) {
        return out;
    }
    out.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
        int high = nibble(hex[i]);
        int low = nibble(hex[i + 1]);
        if (high < 0 || low < 0) {
            return {};
        }
        out.push_back(static_cast<uint8_t>((high << 4) | low));
    }
    return out;
}

ByteVector toBytes(const std::string& text) {
    return ByteVector(reinterpret_cast<const uint8_t*>(text.data()),
                      reinterpret_cast<const uint8_t*>(text.data()) + text.size());
}

std::string toString(const ByteVector& bytes) {
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

} // namespace tesla
